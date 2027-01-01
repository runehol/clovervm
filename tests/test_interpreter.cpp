#include "api/extension_handle.h"
#include "builtin_types/bigint.h"
#include "builtin_types/dict.h"
#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/list_iterator.h"
#include "builtin_types/module_object.h"
#include "builtin_types/range_iterator.h"
#include "builtin_types/slice.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "builtin_types/tuple_iterator.h"
#include "bytecode/bytecode_decoder.h"
#include "bytecode/bytecode_operands.h"
#include "bytecode/code_object_builder.h"
#include "bytecode/code_object_print.h"
#include "compiler/codegen.h"
#include "compiler/compilation_unit.h"
#include "compiler/parser.h"
#include "compiler/scope.h"
#include "compiler/token_print.h"
#include "compiler/tokenizer.h"
#include "gc/write_barrier.h"
#include "gc_test_helpers.h"
#include "import_system/module_global.h"
#include "memory/heap_constants.h"
#include "memory/managed_frame_roots.h"
#include "memory/native_root_slots.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/bound_method.h"
#include "object_model/cell.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/heap_ptr.h"
#include "object_model/instance.h"
#include "object_model/native_function.h"
#include "object_model/shape.h"
#include "object_model/slot_dict.h"
#include "object_model/typed_value.h"
#include "object_model/validity_cell.h"
#include "object_model/value_string.h"
#include "runtime/exception_object.h"
#include "runtime/interpreter.h"
#include "runtime/operator_frame.h"
#include "runtime/operator_walk.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include "test_helpers.h"
#include "thread_roots.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <fmt/xchar.h>
#include <gtest/gtest.h>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace cl;

static constexpr int64_t kMinSmi = -288230376151711744LL;

static std::wstring cl_test_string_to_wstring(TValue<String> string)
{
    String *str = string.extract();
    return std::wstring(str->data, size_t(str->count.extract()));
}

static void expect_thread_python_error(ThreadState *thread,
                                       const wchar_t *expected_type_name,
                                       const wchar_t *expected_message)
{
    ASSERT_TRUE(thread->has_pending_exception());
    if(std::wstring(expected_type_name) == L"StopIteration" &&
       thread->pending_exception_kind() == PendingExceptionKind::StopIteration)
    {
        EXPECT_EQ(std::wstring(L""), std::wstring(expected_message));
        return;
    }
    ASSERT_EQ(PendingExceptionKind::Object, thread->pending_exception_kind());
    TValue<Exception> exception = thread->pending_exception_object();
    EXPECT_EQ(std::wstring(expected_type_name),
              cl_test_string_to_wstring(
                  exception.extract()->get_shape()->get_class()->get_name()));
    EXPECT_EQ(std::wstring(expected_message),
              cl_test_string_to_wstring(
                  cl::test::native_exception_message(exception)));
}

static void expect_python_error(const wchar_t *source,
                                const wchar_t *expected_type_name,
                                const wchar_t *expected_message)
{
    test::FileRunner file_runner(source);
    EXPECT_TRUE(file_runner.return_value.is_exception_marker());
    expect_thread_python_error(file_runner.test_context().thread(),
                               expected_type_name, expected_message);
}

static void expect_string_value(Value actual, const wchar_t *expected)
{
    ASSERT_TRUE(has_native_layout<String>(actual));
    EXPECT_STREQ(expected,
                 string_as_wchar_t(TValue<String>::from_value_assumed(actual)));
}

static int64_t g_next_counter = 0;

static Value native_next_counter(ThreadState *thread)
{
    return Value::from_smi(g_next_counter++);
}

static Value native_zero(ThreadState *thread) { return Value::from_smi(17); }

static Value native_sum7(ThreadState *thread, Value arg0, Value arg1,
                         Value arg2, Value arg3, Value arg4, Value arg5,
                         Value arg6)
{
    return Value::from_smi(arg0.get_smi() + arg1.get_smi() + arg2.get_smi() +
                           arg3.get_smi() + arg4.get_smi() + arg5.get_smi() +
                           arg6.get_smi());
}

static Value *innermost_interpreted_frame()
{
    Value *first = nullptr;
    NativeStackWalk::from_native_safepoint().visit_frames(
        [&](Value *fp, const char *site, const Value *, const Value *) {
            if(classify_frame(site) != StaticFrameKind::Interpreter)
                return;
            if(!first)
                first = fp;
        });
    return first;
}

static Value native_weave_inner(ThreadState *thread)
{
    EXPECT_EQ(2u, thread->managed_entry_depth());
    EXPECT_NE(nullptr, innermost_interpreted_frame());
    return Value::from_smi(23);
}

// Both the object and the callback arrive on the stack under System V.
static Value native_weave_outer(ThreadState *thread, Value, Value, Value, Value,
                                Value, Value object, Value inner_function)
{
    EXPECT_EQ(1u, thread->managed_entry_depth());
    EXPECT_NE(nullptr, innermost_interpreted_frame());
    Value *caller = innermost_interpreted_frame();
    EXPECT_TRUE(
        has_native_layout<CodeObject>(caller[FrameHeaderCodeObjectOffset]));
    StackRoot<> held(thread, object);
    StackRoot<TValue<Function>> inner(
        thread, TValue<Function>::from_value_assumed(inner_function));
    Value result = Value::None();
    for(int call = 0; call < 2; ++call)
    {
        result =
            thread->call_clovervm_function(inner.value(), held.raw_value());
        EXPECT_EQ(1u, thread->managed_entry_depth());
        EXPECT_EQ(caller, innermost_interpreted_frame());
        if(result.is_exception_marker())
        {
            return result;
        }
    }
    return Value::from_smi(result.get_smi() + 19);
}

static Value native_increment(ThreadState *thread, Value value)
{
    if(!value.is_smi())
    {
        throw std::runtime_error("native_increment expected a smi");
    }
    return Value::from_smi(value.get_smi() + 1);
}

static Value native_add(ThreadState *thread, Value left, Value right)
{
    if(!left.is_smi() || !right.is_smi())
    {
        throw std::runtime_error("native_add expected smi arguments");
    }
    return Value::from_smi(left.get_smi() + right.get_smi());
}

static Value native_add_three(ThreadState *thread, Value left, Value right,
                              Value third)
{
    if(!left.is_smi() || !right.is_smi() || !third.is_smi())
    {
        throw std::runtime_error("native_add_three expected smi arguments");
    }
    return Value::from_smi(left.get_smi() + right.get_smi() + third.get_smi());
}

static Value native_stop_iteration_with_value(ThreadState *thread)
{
    return active_thread()->set_pending_stop_iteration_value(
        Value::from_smi(123));
}

static Value native_marker_without_pending_exception(ThreadState *thread)
{
    return Value::exception_marker();
}

static Value native_base_exception_with_message(ThreadState *thread)
{
    ClassObject *cls =
        active_thread()->class_for_native_layout(NativeLayoutId::Exception);
    return active_thread()->set_pending_exception_string(
        TValue<ClassObject>::from_oop(cls), L"boom");
}

static void *g_every_safepoint_reclamation_target_address = nullptr;

static Value
native_large_tuple_for_every_safepoint_reclamation(ThreadState *thread)
{
    size_t tuple_size = LargeAllocationSize / sizeof(Value);
    return active_thread()->make_object_value<Tuple>(tuple_size).raw_value();
}

static Value
native_capture_every_safepoint_reclamation_target(ThreadState *thread,
                                                  Value value)
{
    assert(value.is_ptr());
    assert(value.get_ptr<Object>()->native_layout_id() ==
           NativeLayoutId::Tuple);
    g_every_safepoint_reclamation_target_address = value.as.ptr;
    assert(thread->get_machine()
               ->get_slab_pool()
               .contains_active_address_for_testing(value.as.ptr));
    return Value::from_smi(0);
}

static Value native_every_safepoint_reclamation_ping(ThreadState *thread)
{
    return Value::from_smi(1);
}

template <typename T>
static void store_global_to_module_for_test(test::VmTestContext &test_context,
                                            CodeObject *code_object,
                                            const wchar_t *name, T value)
{
    TValue<String> name_value(
        test_context.vm().get_or_create_interned_string_value(name));
    ASSERT_TRUE(store_module_global(
        test_context.thread(), code_object->get_defining_module().extract(),
        name_value, value.raw_value()));
}

static void store_global_to_module_for_test(test::VmTestContext &test_context,
                                            CodeObject *code_object,
                                            const wchar_t *name,
                                            Expected<TValue<Function>> value)
{
    ASSERT_TRUE(value.has_value());
    store_global_to_module_for_test(test_context, code_object, name,
                                    value.value());
}

static Value load_global_from_module_for_test(ThreadState *thread,
                                              CodeObject *code_object,
                                              TValue<String> name)
{
    return load_module_global(
        thread, code_object->get_defining_module().extract(), name);
}

static Value make_test_function(test::VmTestContext &test_context,
                                const wchar_t *name, const wchar_t *source)
{
    StackHeapRoot<CodeObject> code_object(test_context.thread(),
                                          test_context.compile_file(source));
    (void)test_context.thread()->run_clovervm_code_object(code_object.get());

    TValue<String> name_value(
        test_context.vm().get_or_create_interned_string_value(name));
    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_object.get(), name_value);
    assert(function_value.is_ptr());
    assert(function_value.get_ptr<Object>()->native_layout_id() ==
           NativeLayoutId::Function);
    return function_value;
}

static CodeObject *make_raise_unwind_code(test::VmTestContext &test_context,
                                          Value raised)
{
    TValue<String> name =
        test_context.vm().get_or_create_interned_string_value(L"<raise-test>");
    CodeObjectBuilder builder(
        &test_context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(test_context.make_test_module_object(
            name, test_context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    uint32_t constant_idx = builder.allocate_constant(raised).value();
    builder.emit_lda_constant(0, constant_idx).value();
    builder.emit_raise_unwind(0).value();
    builder.emit_return(0).value();
    return builder.finalize().value();
}

static CodeObject *
make_truthiness_conversion_code(test::VmTestContext &test_context,
                                Bytecode truthiness_opcode, Value value)
{
    assert(truthiness_opcode == Bytecode::ToBool ||
           truthiness_opcode == Bytecode::ToBoolNot);
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<String> name = test_context.vm().get_or_create_interned_string_value(
        L"<truthiness-conversion-test>");
    CodeObjectBuilder builder(
        &test_context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(test_context.make_test_module_object(
            name, test_context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    uint32_t constant_idx = builder.allocate_constant(value).value();
    builder.emit_lda_constant(0, constant_idx).value();
    if(truthiness_opcode == Bytecode::ToBool)
    {
        builder.emit_to_bool(0).value();
    }
    else
    {
        builder.emit_to_bool_not(0).value();
    }
    builder.emit_return(0).value();
    return builder.finalize().value();
}

static Value run_truthiness_conversion(test::VmTestContext &test_context,
                                       Bytecode truthiness_opcode, Value value)
{
    CodeObject *code_object =
        make_truthiness_conversion_code(test_context, truthiness_opcode, value);
    return test_context.thread()->run_clovervm_code_object(code_object);
}

static CodeObject *
make_return_exception_marker_to_native_code(test::VmTestContext &test_context)
{
    TValue<String> name = test_context.vm().get_or_create_interned_string_value(
        L"<return-exception-marker-to-native-test>");
    CodeObjectBuilder builder(
        &test_context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(test_context.make_test_module_object(
            name, test_context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    builder.n_parameters() = 1;
    builder.n_positional_parameters() = 1;
    builder.function_signature().n_pos_or_kw_parameters = 1;
    builder.emit_return_exception_marker_to_native(0).value();
    return builder.finalize().value();
}

static Value run_is_instance_of_known_class(test::VmTestContext &test_context,
                                            Value value, ClassObject *cls)
{
    TValue<String> name = test_context.vm().get_or_create_interned_string_value(
        L"<is-instance-of-known-class-test>");
    CodeObjectBuilder builder(
        &test_context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(test_context.make_test_module_object(
            name, test_context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    uint32_t value_idx = builder.allocate_constant(value).value();
    uint32_t class_idx =
        builder.allocate_constant(Value::from_oop(cls)).value();
    builder.emit_lda_constant(0, value_idx).value();
    builder.emit_is_instance_of_known_class(0, class_idx).value();
    builder.emit_return(0).value();
    CodeObject *code_obj = builder.finalize().value();
    return test_context.thread()->run_clovervm_code_object(code_obj);
}

TEST(Interpreter, nop_preserves_accumulator_and_falls_through)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(L"42\n");
    ASSERT_EQ(Bytecode::Return, Bytecode(code->code.back()));
    code->code.insert(code->code.end() - 1, uint8_t(Bytecode::Nop));
    code->source_offsets.insert(code->source_offsets.end() - 1, 0);

    EXPECT_EQ(Value::from_smi(42),
              context.thread()->run_clovervm_code_object(code));
}

TEST(Interpreter, lda_smi_sign_extends_each_width_and_resumes_compact_dispatch)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    auto run = [&](std::initializer_list<uint8_t> instruction) {
        CodeObject *code = context.compile_file(L"pass\n");
        code->code = {uint8_t(Bytecode::Enter), 0, 0};
        code->code.insert(code->code.end(), instruction.begin(),
                          instruction.end());
        code->code.push_back(uint8_t(Bytecode::Nop));
        code->code.push_back(uint8_t(Bytecode::Return));
        code->source_offsets.resize(code->code.size());
        return context.thread()->run_clovervm_code_object(code);
    };

    constexpr uint8_t load = uint8_t(Bytecode::LdaSmi);
    EXPECT_EQ(Value::from_smi(-128), run({load, 0x80}));
    EXPECT_EQ(Value::from_smi(-32768),
              run({uint8_t(Bytecode::Wide16), load, 0, 0x80}));
    EXPECT_EQ(Value::from_smi(INT32_MIN),
              run({uint8_t(Bytecode::Wide32), load, 0, 0, 0, 0x80}));
}

static void append_wide(CodeObject *code, Bytecode prefix, Bytecode opcode,
                        std::initializer_list<int32_t> operands)
{
    size_t start = code->code.size();
    code->code.push_back(uint8_t(prefix));
    code->code.push_back(uint8_t(opcode));
    const auto &layout =
        read_bytecode_header(code->code.data() + start).layout();
    ASSERT_EQ(layout.operand_count, operands.size());
    code->code.resize(start + layout.length());
    if(layout.continuation_offset)
    {
        size_t tail = start + layout.continuation_offset;
        code->code[tail] = uint8_t(prefix);
        code->code[tail + 1] = uint8_t(
            continuation_opcode(opcode, bytecode_info(opcode).compound_role));
    }
    size_t index = 0;
    for(int32_t value: operands)
        write_operand(code->code.data() + start, layout.operand(index++),
                      value);
}

TEST(Interpreter, mixed_width_register_transfers_preserve_accumulator)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    constexpr Bytecode w16 = Bytecode::Wide16;
    constexpr Bytecode w32 = Bytecode::Wide32;
    auto run = [&](std::optional<RegisterIndex> result = std::nullopt) {
        CodeObject *code = context.compile_file(L"pass\n");
        code->n_temporaries = 32772;
        code->interpreter_below_fp_slots = 32772 + FrameBelowFpSlots;
        code->code = {uint8_t(Bytecode::Enter), 4, 0x80,
                      uint8_t(Bytecode::LdaSmi), 42};
        append_wide(code, w16, Bytecode::Star, {-129});
        append_wide(code, w32, Bytecode::Mov, {-32769, -129});
        append_wide(code, w16, Bytecode::MovSmi, {-129, INT16_MIN});
        append_wide(code, w16, Bytecode::Mov, {-130, -129});
        append_wide(code, w32, Bytecode::MovSmi, {-32770, INT32_MIN});
        append_wide(code, w32, Bytecode::Star, {-32771});
        if(result.has_value())
        {
            code->code.push_back(uint8_t(Bytecode::LdaNone));
            append_wide(code, *result < INT16_MIN ? w32 : w16, Bytecode::Ldar,
                        {*result});
        }
        code->code.push_back(uint8_t(Bytecode::Return));
        code->source_offsets.resize(code->code.size());
        return context.thread()->run_clovervm_code_object(code);
    };

    EXPECT_EQ(Value::from_smi(42), run());
    EXPECT_EQ(Value::from_smi(42), run(-32771));
    EXPECT_EQ(Value::from_smi(42), run(-32769));
    EXPECT_EQ(Value::from_smi(INT16_MIN), run(-130));
    EXPECT_EQ(Value::from_smi(INT32_MIN), run(-32770));
}

TEST(Interpreter, trace_wide_instructions_once_at_prefix_pcs)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(L"pass\n");
    constexpr uint8_t load = uint8_t(Bytecode::LdaSmi);
    code->code = {uint8_t(Bytecode::Enter),
                  0,
                  0,
                  uint8_t(Bytecode::Wide16),
                  load,
                  0,
                  1,
                  uint8_t(Bytecode::Wide32),
                  load,
                  0,
                  0,
                  1,
                  0,
                  load,
                  7,
                  uint8_t(Bytecode::Return)};
    code->source_offsets.resize(code->code.size());
    context.thread()->set_trace_interpreter_instructions(true);
    testing::internal::CaptureStderr();
    Value actual = context.thread()->run_clovervm_code_object(code);
    std::string trace = testing::internal::GetCapturedStderr();

    EXPECT_EQ(Value::from_smi(7), actual);
    EXPECT_NE(std::string::npos, trace.find("    3 Wide16 LdaSmi 256\n"
                                            "    7 Wide32 LdaSmi 65536\n"
                                            "   13 LdaSmi 7\n"
                                            "   15 Return\n"))
        << trace;
}

TEST(Interpreter, wide_dispatch_rejects_compact_only_handlers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(L"pass\n");
    for(Bytecode prefix: {Bytecode::Wide16, Bytecode::Wide32})
        for(Bytecode opcode:
            {Bytecode::LdaTrue, Bytecode::CallRuntimeIntrinsic0})
        {
            SCOPED_TRACE(bytecode_name(prefix));
            SCOPED_TRACE(bytecode_name(opcode));
            code->code = {uint8_t(Bytecode::Enter),
                          0,
                          0,
                          uint8_t(prefix),
                          uint8_t(opcode),
                          uint8_t(RuntimeIntrinsic0::Globals),
                          uint8_t(Bytecode::Return)};
            code->source_offsets.resize(code->code.size());
            EXPECT_TRUE(context.thread()
                            ->run_clovervm_code_object(code)
                            .is_exception_marker());
            expect_thread_python_error(context.thread(), L"SystemError",
                                       L"Unknown opcode");
            context.thread()->clear_pending_exception();
        }
}

static Value run_wide_known_class(test::VmTestContext &context, Bytecode prefix,
                                  Bytecode opcode, ClassObject *cls)
{
    StackHeapRoot<ClassObject> target(context.thread(), cls);
    CodeObject *code = context.compile_file(L"pass\n");
    int32_t index = prefix == Bytecode::Wide16 ? 32768 : 65536;
    code->constant_table.resize(index, Member<Value>(Value::None()));
    code->constant_table.emplace_back(Value::from_oop(target.get()));
    code->code = {uint8_t(Bytecode::Enter), 0, 0, uint8_t(Bytecode::LdaTrue)};
    append_wide(code, prefix, opcode, {index});
    code->code.push_back(uint8_t(Bytecode::Return));
    code->source_offsets.resize(code->code.size());
    return context.thread()->run_clovervm_code_object(code);
}

TEST(Interpreter, wide_known_class_allocations_check_native_layout)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    struct Case
    {
        Bytecode opcode;
        const wchar_t *name;
        NativeLayoutId layout;
    };
    constexpr Case cases[] = {
        {Bytecode::CreateInstanceKnownClass, L"object",
         NativeLayoutId::Instance},
        {Bytecode::CreateListKnownClass, L"list", NativeLayoutId::List},
        {Bytecode::CreateExceptionKnownClass, L"ValueError",
         NativeLayoutId::Exception},
        {Bytecode::CreateStopIterationKnownClass, L"StopIteration",
         NativeLayoutId::StopIteration},
    };
    for(Bytecode prefix: {Bytecode::Wide16, Bytecode::Wide32})
    {
        SCOPED_TRACE(bytecode_name(prefix));
        for(const Case &item: cases)
        {
            SCOPED_TRACE(bytecode_name(item.opcode));
            StackHeapRoot<ClassObject> cls(
                thread, thread->class_for_builtin_name(item.name));
            Value result =
                run_wide_known_class(context, prefix, item.opcode, cls.get());
            ASSERT_TRUE(result.is_ptr());
            EXPECT_EQ(item.layout,
                      result.get_ptr<Object>()->native_layout_id());
            EXPECT_EQ(cls.get(), thread->class_of_value(result));

            Value error = run_wide_known_class(context, prefix, item.opcode,
                                               context.vm().tuple_class());
            ASSERT_TRUE(error.is_exception_marker());
            expect_thread_python_error(
                thread, L"TypeError",
                L"native instance layout requires a builtin allocator");
            thread->clear_pending_exception();
        }
    }
}

TEST(Interpreter, wide_known_class_checks_exact_inherited_and_unrelated_types)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(Bytecode prefix: {Bytecode::Wide16, Bytecode::Wide32})
    {
        SCOPED_TRACE(bytecode_name(prefix));
        auto check = [&](ClassObject *cls) {
            return run_wide_known_class(context, prefix,
                                        Bytecode::IsInstanceOfKnownClass, cls);
        };
        EXPECT_EQ(Value::True(), check(context.vm().bool_class()));
        EXPECT_EQ(Value::True(), check(context.vm().int_class()));
        EXPECT_EQ(Value::False(), check(context.vm().str_class()));
    }
}

TEST(Interpreter, is_instance_of_known_class_handles_inline_values)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    EXPECT_EQ(Value::True(),
              run_is_instance_of_known_class(test_context, Value::from_smi(42),
                                             test_context.vm().int_class()));
    EXPECT_EQ(Value::True(),
              run_is_instance_of_known_class(test_context, Value::True(),
                                             test_context.vm().int_class()));
    EXPECT_EQ(Value::False(),
              run_is_instance_of_known_class(test_context, Value::from_smi(42),
                                             test_context.vm().str_class()));
}

TEST(Interpreter, is_instance_of_known_class_follows_mro)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    TValue<String> base_name(
        test_context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        test_context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> sibling_name(
        test_context.vm().get_or_create_interned_string_value(L"Sibling"));
    StackHeapRoot<ClassObject> base(
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), base_name, 2,
            test_context.vm().object_class(), NativeLayoutId::Instance));
    ClassObject *child = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), child_name, 2, base.get(),
        NativeLayoutId::Instance);
    StackHeapRoot<ClassObject> sibling(
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), sibling_name, 2,
            test_context.vm().object_class(), NativeLayoutId::Instance));
    StackHeapRoot<Instance> obj(
        test_context.thread(),
        test_context.thread()->make_internal_raw<Instance>(child));

    EXPECT_EQ(Value::True(),
              run_is_instance_of_known_class(
                  test_context, Value::from_oop(obj.get()), child));
    EXPECT_EQ(Value::True(),
              run_is_instance_of_known_class(
                  test_context, Value::from_oop(obj.get()), base.get()));
    EXPECT_EQ(Value::True(), run_is_instance_of_known_class(
                                 test_context, Value::from_oop(obj.get()),
                                 test_context.vm().object_class()));
    EXPECT_EQ(Value::False(),
              run_is_instance_of_known_class(
                  test_context, Value::from_oop(obj.get()), sibling.get()));
}

TEST(Interpreter, assert_statement_raises_assertion_error)
{
    expect_python_error(L"assert False\n", L"AssertionError", L"");
}

TEST(Interpreter, assert_statement_raises_assertion_error_with_message)
{
    expect_python_error(L"assert False, \"basic math is broken\"\n",
                        L"AssertionError", L"basic math is broken");
}

TEST(Interpreter, assert_statement_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    assert False\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"AssertionError", L"");
}

TEST(Interpreter, to_bool_converts_immediate_truthiness)
{
    test::VmTestContext test_context;

    EXPECT_EQ(Value::False(),
              run_truthiness_conversion(test_context, Bytecode::ToBool,
                                        Value::from_smi(0)));
    EXPECT_EQ(Value::True(),
              run_truthiness_conversion(test_context, Bytecode::ToBool,
                                        Value::from_smi(7)));
    EXPECT_EQ(Value::False(),
              run_truthiness_conversion(test_context, Bytecode::ToBool,
                                        Value::False()));
    EXPECT_EQ(Value::True(),
              run_truthiness_conversion(test_context, Bytecode::ToBool,
                                        Value::True()));
    EXPECT_EQ(Value::False(),
              run_truthiness_conversion(test_context, Bytecode::ToBool,
                                        Value::None()));
}

TEST(Interpreter, to_bool_not_inverts_immediate_truthiness)
{
    test::VmTestContext test_context;

    EXPECT_EQ(Value::True(),
              run_truthiness_conversion(test_context, Bytecode::ToBoolNot,
                                        Value::from_smi(0)));
    EXPECT_EQ(Value::False(),
              run_truthiness_conversion(test_context, Bytecode::ToBoolNot,
                                        Value::from_smi(7)));
    EXPECT_EQ(Value::True(),
              run_truthiness_conversion(test_context, Bytecode::ToBoolNot,
                                        Value::False()));
    EXPECT_EQ(Value::False(),
              run_truthiness_conversion(test_context, Bytecode::ToBoolNot,
                                        Value::True()));
    EXPECT_EQ(Value::True(),
              run_truthiness_conversion(test_context, Bytecode::ToBoolNot,
                                        Value::None()));
}

TEST(Interpreter, truthiness_conversion_handles_float_truthiness)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation(test_context.thread());

    StackRoot<TValue<Float>> zero(
        test_context.thread(),
        test_context.thread()->make_object_value<Float>(0.0));
    StackRoot<TValue<Float>> one(
        test_context.thread(),
        test_context.thread()->make_object_value<Float>(1.0));
    test_context.vm().request_collection(cl::CollectionKind::Full);

    EXPECT_EQ(Value::False(),
              run_truthiness_conversion(test_context, Bytecode::ToBool,
                                        zero.raw_value()));
    EXPECT_EQ(Value::True(),
              run_truthiness_conversion(test_context, Bytecode::ToBool,
                                        one.raw_value()));
    EXPECT_EQ(Value::True(),
              run_truthiness_conversion(test_context, Bytecode::ToBoolNot,
                                        zero.raw_value()));
    EXPECT_EQ(Value::False(),
              run_truthiness_conversion(test_context, Bytecode::ToBoolNot,
                                        one.raw_value()));
}

TEST(Interpreter, truthiness_conversion_handles_string_truthiness)
{
    test::VmTestContext test_context;

    Value string_value = test_context.vm()
                             .get_or_create_interned_string_value(L"truthy")
                             .raw_value();
    Value result =
        run_truthiness_conversion(test_context, Bytecode::ToBool, string_value);
    EXPECT_EQ(Value::True(), result);
}

TEST(Interpreter, truthiness_conversion_opcodes_are_printed)
{
    test::VmTestContext test_context;
    CodeObject *code_object = make_truthiness_conversion_code(
        test_context, Bytecode::ToBoolNot, Value::from_smi(1));

    std::string printed = fmt::to_string(*code_object);
    EXPECT_NE(std::string::npos, printed.find("ToBoolNot"));
}

TEST(Interpreter, raise_statement_raises_exception_class)
{
    expect_python_error(L"raise ValueError\n", L"ValueError", L"");
}

TEST(Interpreter, raise_statement_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    raise ValueError\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"ValueError", L"");
}

TEST(Interpreter, run_clovervm_code_object_returns_pending_exception)
{
    expect_python_error(L"raise ValueError\n", L"ValueError", L"");
}

TEST(Interpreter, trace_interpreter_instructions_prints_executed_bytecode)
{
    test::VmTestContext test_context;
    test_context.thread()->set_trace_interpreter_instructions(true);

    testing::internal::CaptureStderr();
    Value actual = test_context.run_file(L"def f():\n"
                                         L"    return 7\n"
                                         L"f()\n");
    std::string trace = testing::internal::GetCapturedStderr();

    EXPECT_EQ(Value::from_smi(7), actual);
    EXPECT_NE(std::string::npos, trace.find(">>> enter f\n"));
    EXPECT_NE(std::string::npos, trace.find("CallPositional"));
    EXPECT_NE(std::string::npos, trace.find("LdaSmi 7"));
    EXPECT_NE(std::string::npos, trace.find("Return"));
}

TEST(Interpreter, tracing_switches_across_warmed_positional_and_keyword_calls)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    StackRoot<> caller(thread, context.run_file(LR"(
def positional(x):
    return x

def keyword(y):
    return y

def caller():
    return keyword(y=positional(42))

caller
)"));
    ASSERT_TRUE(has_native_layout<Function>(caller.value()));
    for(bool enabled: {false, true, false})
    {
        thread->set_trace_interpreter_instructions(enabled);
        testing::internal::CaptureStderr();
        Value result = thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(caller.value()));
        std::string trace = testing::internal::GetCapturedStderr();
        ASSERT_EQ(Value::from_smi(42), result);
        if(enabled)
        {
            EXPECT_NE(std::string::npos, trace.find(">>> enter positional\n"))
                << trace;
            EXPECT_NE(std::string::npos, trace.find(">>> enter keyword\n"))
                << trace;
        }
        else
            EXPECT_TRUE(trace.empty()) << trace;
    }
}

TEST(Interpreter, try_bare_except_handler_can_raise)
{
    expect_python_error(L"try:\n"
                        L"    raise ValueError\n"
                        L"except:\n"
                        L"    raise TypeError\n",
                        L"TypeError", L"");
}

TEST(Interpreter, del_global_removes_binding)
{
    expect_python_error(L"value = 7\n"
                        L"del value\n"
                        L"value\n",
                        L"NameError", L"name 'value' is not defined");
}

TEST(Interpreter, del_missing_global_raises_name_error)
{
    expect_python_error(L"del missing\n", L"NameError",
                        L"name 'missing' is not defined");
}

TEST(Interpreter, module_without_explicit_builtins_uses_default_builtins)
{
    test::FileRunner file_runner(L"range(1)\n");
    Value actual = file_runner.return_value;

    ASSERT_TRUE(actual.is_ptr());
    ASSERT_EQ(NativeLayoutId::RangeIterator,
              actual.get_ptr<Object>()->native_layout_id());
}

TEST(Interpreter, del_local_variable_removes_binding)
{
    expect_python_error(L"def clear(value):\n"
                        L"    del value\n"
                        L"    return value\n"
                        L"clear(7)\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'value' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, loop_local_read_after_delete_can_still_raise)
{
    expect_python_error(L"def f(n):\n"
                        L"    x = 1\n"
                        L"    for i in range(n):\n"
                        L"        x\n"
                        L"        del x\n"
                        L"    return 0\n"
                        L"f(2)\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, while_condition_after_delete_can_still_raise)
{
    expect_python_error(L"def f():\n"
                        L"    x = 1\n"
                        L"    while x:\n"
                        L"        del x\n"
                        L"    return 0\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, loop_break_after_delete_ignores_unreachable_assignment)
{
    expect_python_error(L"def f():\n"
                        L"    x = 1\n"
                        L"    while x:\n"
                        L"        del x\n"
                        L"        break\n"
                        L"        x = 1\n"
                        L"    return x\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, loop_continue_after_delete_ignores_unreachable_assignment)
{
    expect_python_error(L"def f():\n"
                        L"    x = 1\n"
                        L"    for i in range(2):\n"
                        L"        if i:\n"
                        L"            return x\n"
                        L"        del x\n"
                        L"        continue\n"
                        L"        x = 1\n"
                        L"    return 0\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, try_handler_entry_accounts_for_protected_prefix_delete)
{
    expect_python_error(L"def boom():\n"
                        L"    1 / 0\n"
                        L"def f():\n"
                        L"    x = 1\n"
                        L"    try:\n"
                        L"        del x\n"
                        L"        boom()\n"
                        L"        x = 1\n"
                        L"    except ZeroDivisionError:\n"
                        L"        pass\n"
                        L"    return x\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, finally_entry_accounts_for_protected_prefix_delete)
{
    expect_python_error(L"def boom():\n"
                        L"    1 / 0\n"
                        L"def f():\n"
                        L"    x = 1\n"
                        L"    try:\n"
                        L"        del x\n"
                        L"        boom()\n"
                        L"        x = 1\n"
                        L"    finally:\n"
                        L"        x\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, finally_entry_accounts_for_handler_prefix_delete)
{
    expect_python_error(L"def f():\n"
                        L"    x = 1\n"
                        L"    try:\n"
                        L"        raise ValueError\n"
                        L"    except ValueError:\n"
                        L"        del x\n"
                        L"    finally:\n"
                        L"        return x\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, with_suppressed_exception_accounts_for_body_prefix_delete)
{
    expect_python_error(L"class Manager:\n"
                        L"    def __enter__(self):\n"
                        L"        return self\n"
                        L"    def __exit__(self, typ, exc, tb):\n"
                        L"        return True\n"
                        L"def f():\n"
                        L"    x = 1\n"
                        L"    with Manager():\n"
                        L"        del x\n"
                        L"        raise ValueError\n"
                        L"        x = 1\n"
                        L"    return x\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, assert_message_expression_gets_scope_analysis)
{
    expect_python_error(L"def f():\n"
                        L"    assert False, missing\n"
                        L"    missing = 1\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'missing' where it is "
                        L"not associated with a value");
}

TEST(Interpreter, del_missing_local_raises_unbound_local_error)
{
    expect_python_error(L"def clear():\n"
                        L"    del value\n"
                        L"clear()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'value' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, local_read_before_assignment_raises_unbound_local_error)
{
    expect_python_error(L"def read_before_write():\n"
                        L"    value\n"
                        L"    value = 7\n"
                        L"read_before_write()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'value' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, conditional_local_assignment_raises_on_missing_path)
{
    expect_python_error(L"def maybe_write(flag):\n"
                        L"    if flag:\n"
                        L"        value = 7\n"
                        L"    return value\n"
                        L"maybe_write(False)\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'value' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, function_rejects_duplicate_parameters)
{
    struct Case
    {
        const wchar_t *source;
        const wchar_t *name;
    };
    for(const auto &[source, name]:
        {Case{L"def f(a, a): pass\n", L"a"},
         Case{L"def f(a, /, *, a=1): pass\n", L"a"},
         Case{L"def f(*args, **args): pass\n", L"args"},
         Case{L"def outer():\n"
              L"    if False:\n"
              L"        def inner(x, /, x): pass\n",
              L"x"}})
    {
        std::wstring message = L"duplicate argument '" + std::wstring(name) +
                               L"' in function definition";
        expect_python_error(source, L"SyntaxError", message.c_str());
    }

    test::FileRunner file_runner(L"def outer(x):\n"
                                 L"    def inner(x): return x\n"
                                 L"    return inner\n"
                                 L"outer(1)(2)\n");
    EXPECT_EQ(Value::from_smi(2), file_runner.return_value);
}

TEST(Interpreter, function_rejects_debug_parameter)
{
    for(const wchar_t *source:
        {L"def f(__debug__, /): pass\n", L"def f(__debug__): pass\n",
         L"def f(*, __debug__=1): pass\n", L"def f(*__debug__): pass\n",
         L"def f(**__debug__): pass\n",
         L"def f(x: (lambda __debug__: 1)): pass\n"})
    {
        expect_python_error(source, L"SyntaxError",
                            L"cannot assign to __debug__");
    }
}

TEST(Interpreter, discarded_annotations_reject_duplicate_lambda_parameters)
{
    for(const wchar_t *source: {L"def f(x: (lambda a, a: a)): pass\n",
                                L"def f() -> (lambda a, a: a): pass\n",
                                L"value: (lambda a, a: a) = 1\n"})
    {
        expect_python_error(source, L"SyntaxError",
                            L"duplicate argument 'a' in function definition");
    }

    test::FileRunner file_runner(
        L"def f(x: (lambda a=missing: a)) -> (lambda a=missing: a):\n"
        L"    return x\n"
        L"result: (lambda a=missing: a) = f(42)\n"
        L"result\n");
    EXPECT_EQ(Value::from_smi(42), file_runner.return_value);
}

TEST(Interpreter, function_wrong_arity)
{
    expect_python_error(L"def f(a):\n"
                        L"    return a\n"
                        L"f()\n",
                        L"TypeError", L"wrong number of arguments");
    expect_python_error(L"def f(a):\n"
                        L"    return a\n"
                        L"f(1, 2)\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, lambda_uses_function_arguments_and_returns_the_expression)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def take(f):
    return f(4)

@lambda f: f
def decorated():
    return 7

f = lambda x=1, /, y=2, *v, z=3, w, **kw: (x, y, v, z, w, kw)
assert f(w=4) == (1, 2, (), 3, 4, {})
assert f(9, 8, 7, w=6, extra=5) == (9, 8, (7,), 3, 6, {"extra": 5})
assert (lambda x, /: x)(9) == 9
assert (lambda *args: args)(1, 2) == (1, 2)
assert (lambda **kw,: kw)(a=3) == {"a": 3}
assert (lambda *, x=2,: x)() == 2
assert (lambda x: x + 1 if x else 9)(0) == 9
assert take(lambda x: x * 2) == 8
assert (0 if False else lambda: 3)() == 3
assert (lambda f=lambda x: x + 1: f(4))() == 5
assert {"f": lambda: 4}["f"]() == 4
assert [lambda: 5][0]() == 5
assert decorated() == 7
text = lambda: "value"
assert text.__doc__ is None
text() == "value"
)"));
}

TEST(Interpreter, lambda_defaults_and_bodies_have_separate_scopes)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def outer(x):
    read = lambda a=(y := x): (a, x)
    def inc():
        nonlocal x
        x += 1
    inc()
    return read, lambda: y

pair = outer(4)
assert pair[0]() == (4, 5)
assert pair[1]() == 4

def forward(x):
    return lambda y: lambda: lambda: (x, y)

assert forward(8)(9)()() == (8, 9)

def from_default(x):
    return lambda g=lambda: x: g()

assert from_default(5)() == 5

x = 10
shadow = lambda: ((x := 9), lambda: x)
assert shadow()[1]() == 9
assert x == 10

class C:
    x = 20
    method = lambda self, d=x: (d, x)

assert C().method() == (20, 10)

def in_loop(run):
    while run:
        f = lambda saved=(assigned := 3): (saved, (x := 99))
        assert f() == (3, 99)
        break
    return assigned, x

in_loop(True) == (3, 10)
)"));
    expect_python_error(L"x = 7\n(lambda: (x, (x := 2)))()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'x' where it is not "
                        L"associated with a value");
    expect_python_error(L"def outer():\n"
                        L"    f = lambda a=x: a\n"
                        L"    global x\n",
                        L"SyntaxError",
                        L"name is used prior to global declaration");
}

TEST(Interpreter, lambda_observes_nonlocal_writes_after_factory_returns)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def make(value):
    def write(replacement):
        nonlocal value
        value = replacement
    return lambda: value, write

original = []
other = []
replacement = []
first = make(original)
second = make(other)
first_read = first[0]
second_read = second[0]
assert first_read.__code__ is second_read.__code__
assert first_read() is original
assert second_read() is other

first[1](replacement)
assert first_read() is replacement
second_read() is other
)"));
}

TEST(Interpreter, lambdas_in_a_loop_capture_cells_and_evaluate_defaults)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def make(values):
    readers = []
    for value in values:
        readers.append((lambda: value, lambda saved=value: saved))
    return readers

first = []
last = []
values = [first, last]
readers = make(values)
for index in range(len(values)):
    assert readers[index][0]() is last
    assert readers[index][1]() is values[index]
True
)"));
}

TEST(Interpreter, lambda_rejects_invalid_signatures_and_bodies)
{
    const wchar_t *sources[] = {
        L"f = lambda *: 1\n",           L"f = lambda *,: 1\n",
        L"f = lambda *, **kw: 1\n",     L"f = lambda a=1, /, b: a\n",
        L"f = lambda **kw, again: 1\n", L"f = lambda x: int: x\n",
        L"f = lambda x=y:=1: x\n",      L"f = lambda: x := 1\n",
        L"f = lambda: return 1\n",      L"f = True or lambda: 1\n",
        L"f = 0 if lambda: 1 else 2\n",
    };
    for(const wchar_t *source: sources)
    {
        SCOPED_TRACE(source);
        test::VmTestContext context;
        test::expect_compile_python_error(context, source, L"SyntaxError");
    }
    expect_python_error(L"f = lambda x, /, *, x: x\n", L"SyntaxError",
                        L"duplicate argument 'x' in function definition");
    expect_python_error(L"f = lambda __debug__: 1\n", L"SyntaxError",
                        L"cannot assign to __debug__");
}

TEST(Interpreter, function_wrong_arity_unwinds_nested_frames)
{
    expect_python_error(L"def f(a):\n"
                        L"    return a\n"
                        L"def fail():\n"
                        L"    f()\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, positional_calls_save_earlier_arguments_across_nested_calls)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
events = []

def mark(value):
    events.append(value)
    return [value]

def collect(*args):
    return args

def run(x):
    return collect(x, collect(mark(1), (x := mark(2))), x, mark(3))

assert run([0]) == ([0], ([1], [2]), [2], [3])
assert events == [1, 2, 3]

def identity(value):
    return value

assert identity(value=collect(mark(4), mark(5))) == ([4], [5])
assert collect(*collect(mark(6), mark(7))) == ([6], [7])
assert events == [1, 2, 3, 4, 5, 6, 7]
True
)"));
}

TEST(Interpreter, raising_argument_stops_evaluation)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
events = []

def mark(value):
    events.append(value)
    return value

def fail(value):
    raise ValueError

def target(a, b, c):
    events.append("called")

try:
    target(mark(1), fail(mark(2)), mark(3))
except ValueError:
    events.append("caught")
assert events == [1, 2, "caught"]

events.clear()
try:
    target(c=mark(3), a=fail(mark(1)), b=mark(2))
except ValueError:
    events.append("caught")
assert events == [3, 1, "caught"]
True
)"));
}

TEST(Interpreter, descriptor_callable_binds_receiver_without_explicit_arguments)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
class Callable:
    def __call__(self):
        return self

c = Callable()
class Descriptor:
    def __get__(self, obj, owner):
        return c

class Holder:
    m = Descriptor()

def invoke(holder):
    return holder.m()

holder = Holder()
assert invoke(holder) is c
invoke(holder) is c
)"));
}

TEST(Interpreter, empty_positional_spans_preserve_bound_receiver_and_defaults)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
class Receiver:
    def collect(self, value=7, *args):
        return self, value, args

def check(bound, receiver):
    assert bound() == (receiver, 7, ())
    assert bound(value=8) == (receiver, 8, ())
    return bound(value=bound()) == (receiver, (receiver, 7, ()), ())

obj = Receiver()
assert check(obj.collect, obj)
check(obj.collect, obj)
)"));
}

TEST(Interpreter, fixed_positional_entries_preserve_argument_order_and_resume)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    StackRoot<> invoke(thread, context.run_file(LR"(
def zero(): return 0
def one(a): return a
def two(a, b): return 10*a + b
def three(a, b, c): return 100*a + 10*b + c
def four(a, b, c, d=9): return 1000*a + 100*b + 10*c + d
def five(a, b, c, d, e): return 10000*a + 1000*b + 100*c + 10*d + e

def invoke():
    return (zero(), one(1), two(1, 2), three(1, 2, 3),
            four(1, 2, 3, 4), five(1, 2, 3, 4, 5), four(1, 2, 3))
invoke
)"));
    ASSERT_TRUE(has_native_layout<Function>(invoke.value()));
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(invoke.value()));
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        constexpr int expected[] = {0, 1, 12, 123, 1234, 12345, 1239};
        ASSERT_EQ(std::size(expected), values->size());
        for(size_t i = 0; i < std::size(expected); ++i)
            EXPECT_EQ(Value::from_smi(expected[i]), values->item_unchecked(i));
    }

    const auto &caches = native_cast<Function>(invoke.value())
                             ->code_object.extract()
                             ->inline_caches.function_call_caches;
    ASSERT_EQ(7u, caches.size());
    AdaptationEntry generic =
        positional_adaptation_entry(FunctionCallAdaptation::FixedArity);
    for(size_t i = 0; i <= 4; ++i)
    {
        EXPECT_NE(generic, caches[i].adaptation_entry);
        EXPECT_EQ(FunctionCallAdaptation::FixedArity,
                  adaptation_kind(caches[i].adaptation_entry));
    }
    EXPECT_EQ(generic, caches[5].adaptation_entry);
    EXPECT_EQ(positional_adaptation_entry(FunctionCallAdaptation::Defaultable),
              caches[6].adaptation_entry);
}

TEST(Interpreter, positional_cache_reselects_binder_after_call_invalidation)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    StackRoot<> invoke(thread, context.run_file(LR"(
class Callable:
    def __call__(self, x):
        return self.base + x

obj = Callable()
obj.base = 40

def defaults(self, x, y=1):
    return self.base + x + y

def full(self, *args):
    return self.base + args[0] + 2

def invoke(change):
    if change == 1:
        Callable.__call__ = defaults
    elif change == 2:
        Callable.__call__ = full
    return obj(2)

invoke
)"));
    ASSERT_TRUE(has_native_layout<Function>(invoke.value()));
    auto &caches = native_cast<Function>(invoke.value())
                       ->code_object.extract()
                       ->inline_caches.function_call_caches;
    ASSERT_EQ(1u, caches.size());
    const auto &cache = caches.front();
    EXPECT_EQ(nullptr, cache.adaptation_entry);

    auto check = [&](int change, FunctionCallAdaptation kind, int expected) {
        for(int pass = 0; pass < 2; ++pass)
        {
            Value result = thread->call_clovervm_function(
                TValue<Function>::from_value_assumed(invoke.value()),
                Value::from_smi(pass == 0 ? change : 0));
            ASSERT_EQ(Value::from_smi(expected), result);
            EXPECT_EQ(ReceiverBinding::PrependCallable, cache.receiver_binding);
            ASSERT_EQ(positional_adaptation_entry(kind),
                      cache.adaptation_entry);
            EXPECT_EQ(kind, adaptation_kind(cache.adaptation_entry));
        }
    };
    check(0, FunctionCallAdaptation::FixedArity, 42);
    check(1, FunctionCallAdaptation::Defaultable, 43);
    check(2, FunctionCallAdaptation::Full, 44);
}

TEST(Interpreter, keyword_cache_replaces_entry_and_destinations_together)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    StackRoot<> invoke(thread, context.run_file(LR"(
def fixed(x):
    return x
def defaults(y=1, x=0):
    return x + y
def full(**kwargs):
    return kwargs["x"] + 2
def invalid(y):
    return y

targets = (fixed, defaults, full, invalid)
def invoke(index):
    target = targets[index]
    try:
        return target(x=42)
    except TypeError:
        return -1
invoke
)"));
    ASSERT_TRUE(has_native_layout<Function>(invoke.value()));
    auto &caches = native_cast<Function>(invoke.value())
                       ->code_object.extract()
                       ->inline_caches.keyword_call_caches;
    ASSERT_EQ(1u, caches.size());
    const auto &cache = caches.front();
    ASSERT_EQ(nullptr, cache.adaptation_entry);
    auto call = [&](int index) {
        return thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(invoke.value()),
            Value::from_smi(index));
    };
    auto check = [&](int index, FunctionCallAdaptation kind, int32_t slot) {
        for(int pass = 0; pass < 2; ++pass)
        {
            ASSERT_EQ(Value::from_smi(42 + index), call(index));
            ASSERT_EQ(keyword_adaptation_entry(kind), cache.adaptation_entry);
            EXPECT_EQ(kind, adaptation_kind(cache.adaptation_entry));
            ASSERT_EQ(1u, cache.n_kw_args);
            ASSERT_NE(nullptr, cache.keyword_destinations);
            EXPECT_EQ(slot, cache.keyword_destinations[0]);
        }
    };
    check(0, FunctionCallAdaptation::FixedArity, 0);
    check(1, FunctionCallAdaptation::Defaultable, 1);
    const int32_t *destinations = cache.keyword_destinations.get();
    ASSERT_EQ(Value::from_smi(-1), call(3));
    EXPECT_EQ(destinations, cache.keyword_destinations.get());
    EXPECT_EQ(keyword_adaptation_entry(FunctionCallAdaptation::Defaultable),
              cache.adaptation_entry);
    ASSERT_EQ(Value::from_smi(43), call(1));
    check(2, FunctionCallAdaptation::Full, UnmatchedKeyword);
}

TEST(Interpreter, keyword_cache_distinguishes_parameter_zero_from_kwargs)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def f(a, **kw):
    return a, kw

def invoke(value):
    return f(a=value, x=value + 1)

assert invoke(1) == (1, {'x': 2})
invoke(3) == (3, {'x': 4})
)"));
}

TEST(Interpreter, function_keyword_call_rejects_keyword_only_as_positional)
{
    expect_python_error(L"def f(a, *, b=2):\n"
                        L"    return a + b\n"
                        L"f(1, 2)\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, function_keyword_call_rejects_missing_required_keyword_only)
{
    expect_python_error(L"def f(a=1, *, b, c=3):\n"
                        L"    return a + b + c\n"
                        L"f()\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, function_call_positional_rejects_required_keyword_only)
{
    expect_python_error(L"def f(a=1, *, b, c=3):\n"
                        L"    return a + b + c\n"
                        L"f(2)\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, function_positional_only_rejects_keyword_argument)
{
    expect_python_error(L"def f(a, /):\n"
                        L"    return a\n"
                        L"f(a=1)\n",
                        L"TypeError", L"invalid keyword argument");
}

TEST(Interpreter, function_kwargs_rejects_duplicate_formal_fill)
{
    expect_python_error(L"def f(a, **kwargs):\n"
                        L"    return kwargs\n"
                        L"f(1, a=2)\n",
                        L"TypeError", L"invalid keyword argument");
}

TEST(Interpreter, function_kwargs_does_not_absorb_extra_positionals)
{
    expect_python_error(L"def f(a, **kwargs):\n"
                        L"    return kwargs\n"
                        L"f(1, 2)\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, class_constructor_custom_new_with_init_has_no_thunk_yet)
{
    expect_python_error(L"class C:\n"
                        L"    def __new__(cls):\n"
                        L"        return 42\n"
                        L"    def __init__(self):\n"
                        L"        pass\n"
                        L"C()\n",
                        L"TypeError", L"object is not callable");
}

TEST(Interpreter, lexical_captures_share_and_forward_cells)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def outer(seed):
    def middle():
        def read(default=seed):
            return seed, value, default
        return read
    def sibling():
        return value
    value = seed
    read = middle()
    value += 1
    return read, sibling

first = outer(10)
second = outer(20)
assert first[0]() == (10, 11, 10)
assert first[1]() == 11
assert second[0]() == (20, 21, 20)
assert second[1]() == 21

def recursive():
    def recurse(n):
        if n == 0:
            return recurse
        return recurse(n - 1)
    return recurse

recurse = recursive()
assert recurse(3) is recurse

shadow = 19
def global_barrier():
    shadow = 72
    def middle():
        global shadow
        def read():
            return shadow
        return read
    return middle()
assert global_barrier()() == 19
True
)"));
}

TEST(Interpreter, lexical_cell_targets_preserve_binding_semantics)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def locals_and_loops():
    readers = []
    for value in range(3):
        def read():
            return value
        readers.append(read)
    assert readers[0]() == 2
    assert readers[2]() == 2
    assert (value := 37) == 37
    assert readers[1]() == 37
    del value
    return readers[0]

def exception_target():
    try:
        raise ValueError("capture")
    except ValueError as error:
        def read():
            return error
        assert isinstance(read(), ValueError)
        del error
    return read

def annotation_only():
    def read():
        return x
    x: int
    return read

for reader in (locals_and_loops(), exception_target(), annotation_only()):
    try:
        reader()
        assert False
    except NameError:
        pass

def before_own_assignment():
    def read():
        return x
    return x
    x = 1
try:
    before_own_assignment()
    assert False
except UnboundLocalError:
    pass
True
)"));
}

TEST(Interpreter, lexical_captures_in_operator_calls_and_methods)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def make_truth(flag):
    def truth(self):
        return flag
    return truth

class Receiver:
    def make_reader(self):
        value = 31
        def read():
            return value
        return read

Receiver.__bool__ = make_truth(False)
receiver = Receiver()
def probe():
    return not receiver
assert probe()
assert probe()
assert receiver.make_reader()() == 31
True
)"));
}

TEST(Interpreter, lexical_captures_across_class_bodies_are_rejected)
{
    expect_python_error(L"def outer(x):\n"
                        L"    class C:\n"
                        L"        value = x\n",
                        L"SyntaxError",
                        L"closures across class bodies are not supported");
    expect_python_error(L"def outer(x):\n"
                        L"    class C:\n"
                        L"        x = 1\n"
                        L"        def read(self): return x\n",
                        L"SyntaxError",
                        L"closures across class bodies are not supported");
}

// Fill the short local slots so subsequent locals and temporaries need a
// prefix.
static std::wstring wide_local_padding(int count = 128)
{
    std::wstring source;
    for(int i = 0; i < count; ++i)
        source += L"    pad" + std::to_wstring(i) + L" = None\n";
    return source;
}

static void expect_wide_instructions(Value function,
                                     std::initializer_list<Bytecode> opcodes,
                                     OperandWidth width = OperandWidth::Wide16)
{
    ASSERT_TRUE(has_native_layout<Function>(function));
    CodeObject *code = native_cast<Function>(function)->code_object.extract();
    std::array<bool, BytecodeInfoTableSize> seen{};
    BytecodeDecoder decoder(*code);
    for(const auto &block: decoder.blocks())
        for(const auto &op: block.instructions())
            if(op.width() == width)
                seen[size_t(op.encoded_opcode())] = true;
    for(Bytecode opcode: opcodes)
        EXPECT_TRUE(seen[size_t(opcode)]) << bytecode_name(opcode);
}

TEST(Interpreter, distant_local_round_trips_through_star_and_ldar)
{
    std::wstring source = L"def f():\n" + wide_local_padding() +
                          L"    x = 42\n    return x\nf()\n";
    test::VmTestContext context;
    EXPECT_EQ(Value::from_smi(42), context.run_file(source.c_str()));
}

TEST(Interpreter, parameter_beyond_signed_byte_range)
{
    std::wstring source = L"def f(p0";
    for(int32_t idx = 1; idx < 125; ++idx)
        source += L", p" + std::to_wstring(idx);
    source += L"):\n    return p1\nf(*range(125))\n";
    test::VmTestContext context;
    EXPECT_EQ(Value::from_smi(1), context.run_file(source.c_str()));
}

TEST(Interpreter, lexical_capture_crosses_narrow_register_boundary)
{
    // The nested function and closure tuple put the temporary at fp[-128] or
    // fp[-129].
    for(int locals: {126, 127})
    {
        std::wstring source = L"def outer():\n";
        for(int index = 0; index < locals; ++index)
            source += L"    v" + std::to_wstring(index) + L" = 1\n";
        source += L"    def read(): return v125\n    return read\nouter()()\n";
        test::VmTestContext context;
        EXPECT_EQ(Value::from_smi(1), context.run_file(source.c_str()));
    }
}

TEST(Interpreter, copy_free_vars_is_emitted_only_for_incoming_captures)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Value outer_value = make_test_function(context, L"outer", LR"(
def outer(x):
    def leaf():
        return x
    return leaf
)");
    auto *outer = native_cast<Function>(outer_value);
    CodeObject *outer_code = outer->code_object.extract();
    auto prologue = bytecode_length(Bytecode::Enter);
    EXPECT_EQ(0u, outer_code->n_freevars);
    EXPECT_EQ(Bytecode::MakeCell,
              decode_instruction(*outer_code, prologue).encoded_opcode());

    Value leaf_value = context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(outer_value), Value::from_smi(7));
    ASSERT_TRUE(has_native_layout<Function>(leaf_value));
    CodeObject *leaf_code =
        native_cast<Function>(leaf_value)->code_object.extract();
    EXPECT_EQ(1u, leaf_code->n_freevars);
    EXPECT_EQ(Bytecode::CopyFreeVars,
              decode_instruction(*leaf_code, prologue).encoded_opcode());
}

TEST(Interpreter, int_constructor_converts_large_string_to_bigint)
{
    test::VmTestContext context;

    Value positive = context.run_file(L"int('288230376151711744')\n");
    ASSERT_TRUE(has_native_layout<BigInt>(positive));
    expect_string_value(context.run_file(L"str(int('288230376151711744'))\n"),
                        L"288230376151711744");

    Value negative = context.run_file(L"int('-288230376151711745')\n");
    ASSERT_TRUE(has_native_layout<BigInt>(negative));
    expect_string_value(context.run_file(L"str(int('-288230376151711745'))\n"),
                        L"-288230376151711745");
}

TEST(Interpreter, integer_literal_can_be_bigint)
{
    test::VmTestContext context;

    Value literal = context.run_file(L"288230376151711744\n");
    ASSERT_TRUE(has_native_layout<BigInt>(literal));
    expect_string_value(context.run_file(L"str(288230376151711744)\n"),
                        L"288230376151711744");
    EXPECT_EQ(Value::True(),
              context.run_file(
                  L"288_230_376_151_711_744 == int('288230376151711744')\n"));
}

TEST(Interpreter, prefixed_integer_literals)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::from_smi(1), context.run_file(L"0x1\n"));
    EXPECT_EQ(Value::from_smi(7), context.run_file(L"0o7\n"));
    EXPECT_EQ(Value::from_smi(1), context.run_file(L"0b1\n"));
    EXPECT_EQ(Value::from_smi(-65296), context.run_file(L"-0X_Ff_10\n"));
    EXPECT_EQ(Value::from_smi(56), context.run_file(L"0O_7_0\n"));
    EXPECT_EQ(Value::from_smi(2), context.run_file(L"0B_1_0\n"));

    expect_string_value(context.run_file(L"str(0x1_0000_0000_0000_0001)\n"),
                        L"18446744073709551617");
    expect_string_value(
        context.run_file(L"str(0o2_000_000_000_000_000_000_001)\n"),
        L"18446744073709551617");
    expect_string_value(
        context.run_file(L"str(0b1_00000000_00000000_00000000_00000000"
                         L"_00000000_00000000_00000000_00000001)\n"),
        L"18446744073709551617");
}

TEST(Interpreter, negative_integer_literal_can_be_bigint)
{
    test::VmTestContext context;

    Value literal = context.run_file(L"-288230376151711745\n");
    ASSERT_TRUE(has_native_layout<BigInt>(literal));
    expect_string_value(context.run_file(L"str(-288230376151711745)\n"),
                        L"-288230376151711745");
}

TEST(Interpreter, int_constructor_rejects_invalid_string)
{
    expect_python_error(L"int('')\n", L"ValueError",
                        L"invalid literal for int()");
    expect_python_error(L"int('12x')\n", L"ValueError",
                        L"invalid literal for int()");
    expect_python_error(L"int('1__2')\n", L"ValueError",
                        L"invalid literal for int()");
}

TEST(Interpreter, int_constructor_rejects_unsupported_value)
{
    expect_python_error(L"class C:\n"
                        L"    pass\n"
                        L"int(C())\n",
                        L"TypeError",
                        L"int() argument must be a string, a bytes-like object "
                        L"or a real number, not 'C'");
    expect_python_error(L"int(None)\n", L"TypeError",
                        L"int() argument must be a string, a bytes-like object "
                        L"or a real number, not 'NoneType'");
}

TEST(Interpreter, function_keyword_call_rejects_duplicate_formal_fill)
{
    expect_python_error(L"def f(a):\n"
                        L"    return a\n"
                        L"f(1, a=2)\n",
                        L"TypeError", L"invalid keyword argument");
}

TEST(Interpreter, function_keyword_call_rejects_unexpected_keyword)
{
    expect_python_error(L"def f(a):\n"
                        L"    return a\n"
                        L"f(b=1)\n",
                        L"TypeError", L"invalid keyword argument");
}

TEST(Interpreter, function_keyword_call_rejects_missing_required)
{
    expect_python_error(L"def f(a, b=2):\n"
                        L"    return a + b\n"
                        L"f(b=1)\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, function_varargs_still_requires_positional_arguments)
{
    expect_python_error(L"def f(a, *args):\n"
                        L"    return a\n"
                        L"f()\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, class_body_assignment_becomes_class_member)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> cls_name(
        test_context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> value_name(
        test_context.vm().get_or_create_interned_string_value(L"value"));

    CodeObject *code_obj = test_context.compile_file(L"class Cls:\n"
                                                     L"    value = 7\n");
    (void)test_context.thread()->run_clovervm_code_object(code_obj);

    Value cls_value = load_global_from_module_for_test(test_context.thread(),
                                                       code_obj, cls_name);
    ASSERT_TRUE(cls_value.is_ptr());
    ASSERT_EQ(NativeLayoutId::ClassObject,
              cls_value.get_ptr<Object>()->native_layout_id());
    ClassObject *cls = cls_value.get_ptr<ClassObject>();
    EXPECT_EQ(Value::from_smi(7), load_attr(test_context.thread(),
                                            Value::from_oop(cls), value_name));

    Shape *shape = cls->get_shape();
    EXPECT_TRUE(shape->has_flag(ShapeFlag::IsClassObject));
    StorageLocation value_location =
        shape->resolve_present_property(value_name);
    ASSERT_TRUE(value_location.is_found());
    EXPECT_EQ(StorageKind::Inline, value_location.kind);
    EXPECT_EQ(int32_t(ClassObject::class_predefined_slot_count),
              value_location.physical_idx);
    EXPECT_EQ(Value::from_smi(7), cls->read_storage_location(value_location));
    constexpr uint32_t class_metadata_descriptor_count =
        ClassObject::class_metadata_slot_count + 2;
    ASSERT_EQ(class_metadata_descriptor_count + 1, shape->present_count());
    EXPECT_STREQ(L"value",
                 shape->get_property_name(class_metadata_descriptor_count)
                     .extract()
                     ->data);
}

TEST(Interpreter, class_body_attributes_preserve_shape_insertion_order)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> cls_name(
        test_context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> first_name(
        test_context.vm().get_or_create_interned_string_value(L"first"));
    TValue<String> second_name(
        test_context.vm().get_or_create_interned_string_value(L"second"));
    TValue<String> third_name(
        test_context.vm().get_or_create_interned_string_value(L"third"));

    CodeObject *code_obj = test_context.compile_file(L"class Cls:\n"
                                                     L"    first = 1\n"
                                                     L"    second = 2\n"
                                                     L"    third = 3\n");
    (void)test_context.thread()->run_clovervm_code_object(code_obj);

    Value cls_value = load_global_from_module_for_test(test_context.thread(),
                                                       code_obj, cls_name);
    ASSERT_TRUE(cls_value.is_ptr());
    ASSERT_EQ(NativeLayoutId::ClassObject,
              cls_value.get_ptr<Object>()->native_layout_id());
    ClassObject *cls = cls_value.get_ptr<ClassObject>();

    TValue<String> names[] = {first_name, second_name, third_name};
    constexpr uint32_t class_metadata_descriptor_count =
        ClassObject::class_metadata_slot_count + 2;
    for(uint32_t idx = 0; idx < 3; ++idx)
    {
        EXPECT_STREQ(string_as_wchar_t(names[idx]),
                     string_as_wchar_t(cls->get_shape()->get_property_name(
                         class_metadata_descriptor_count + idx)));

        StorageLocation location =
            cls->get_shape()->resolve_present_property(names[idx]);
        ASSERT_TRUE(location.is_found());
        EXPECT_EQ(StorageKind::Inline, location.kind);
        EXPECT_EQ(int32_t(ClassObject::class_predefined_slot_count + idx),
                  location.physical_idx);
        EXPECT_EQ(Value::from_smi(idx + 1),
                  cls->read_storage_location(location));
    }
}

TEST(Interpreter, class_body_readonly_metadata_store_is_rejected)
{
    expect_python_error(L"class Cls:\n"
                        L"    __name__ = 1\n",
                        L"TypeError", L"cannot set read-only class attribute");
}

TEST(Interpreter, set_name_notification_is_explicitly_unsupported)
{
    expect_python_error(L"class Descriptor:\n"
                        L"    def __set_name__(self, owner, name):\n"
                        L"        self.owner = owner\n"
                        L"class Owner:\n"
                        L"    field = Descriptor()\n",
                        L"TypeError",
                        L"__set_name__ notifications are not implemented yet");
}

TEST(Interpreter, store_attr_add_own_property_initializes_instance_slots)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    CodeObject *code_obj = test_context.compile_file(L"class Cls:\n"
                                                     L"    pass\n"
                                                     L"obj = Cls()\n"
                                                     L"obj.first = 1\n"
                                                     L"obj.second = 2\n"
                                                     L"obj\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_TRUE(actual.is_ptr());
    ASSERT_EQ(NativeLayoutId::Instance,
              actual.get_ptr<Object>()->native_layout_id());
    Instance *instance = actual.get_ptr<Instance>();

    EXPECT_EQ(2u, instance->property_slot_count());
    EXPECT_EQ(Value::from_smi(1), instance->inline_slot_base()[0]);
    EXPECT_EQ(Value::from_smi(2), instance->inline_slot_base()[1]);
}

TEST(Interpreter, class_constructor_rejects_non_none_init_return)
{
    expect_python_error(L"class Cls:\n"
                        L"    def __init__(self):\n"
                        L"        return 1\n"
                        L"Cls()\n",
                        L"TypeError",
                        L"__init__ should return None, not a value");
}

TEST(Interpreter, class_constructor_non_none_init_return_unwinds_nested_frames)
{
    expect_python_error(L"class Cls:\n"
                        L"    def __init__(self):\n"
                        L"        return 1\n"
                        L"def fail():\n"
                        L"    Cls()\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"TypeError",
                        L"__init__ should return None, not a value");
}

TEST(Interpreter, str_constructor_rejects_non_string_dunder_str_return)
{
    expect_python_error(L"class C:\n"
                        L"    def __str__(self):\n"
                        L"        return 123\n"
                        L"str(C())\n",
                        L"TypeError", L"__str__ returned non-str");
}

TEST(Interpreter, adjacent_string_and_bytes_literals)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def documented():
    ('first '  # implicit join

     'second')
    'separate statement'

assert documented.__doc__ == 'first second'
assert ('a''b') == 'ab'
text = 'a' \
       'b'
assert text == 'ab'
assert (b'a' rb'\n' b'\x00\xff') == b'a\\n\x00\xff'
True
)"));
}

TEST(Interpreter, short_string_line_joins_decode_text_and_bytes)
{
    test::VmTestContext context;
    for(std::wstring_view newline: {L"\n", L"\r\n", L"\r"})
    {
        std::wstring join = L"\\";
        join += newline;
        std::wstring source = L"assert 'a" + join + L"  b' 'c' == 'a  bc'\n" +
                              L"assert r\"a" + join + L"b\" == 'a\\\\\\nb'\n" +
                              L"assert b'a" + join + L"b' b'c' == b'abc'\n" +
                              L"assert Br'a" + join + L"b' == b'a\\\\\\nb'\n" +
                              L"assert U'a\\\\" + join +
                              L"b' == 'a\\\\b'\nTrue\n";
        EXPECT_EQ(Value::True(), context.run_file(source.c_str()));
    }
}

TEST(Interpreter, float_literal_values)
{
    test::VmTestContext test_context;

    EXPECT_EQ(Value::from_smi(1), test_context.run_file(L"1\n"));

    auto expect_float_literal = [&](const wchar_t *source, double expected) {
        Value actual = test_context.run_file(source);
        ASSERT_TRUE(has_native_layout<Float>(actual));
        EXPECT_DOUBLE_EQ(expected, actual.get_ptr<Float>()->value());
    };

    expect_float_literal(L"1.0\n", 1.0);
    expect_float_literal(L"1.\n", 1.0);
    expect_float_literal(L".5\n", 0.5);
    expect_float_literal(L"1e3\n", 1000.0);
    expect_float_literal(L"1E3\n", 1000.0);
    expect_float_literal(L"1.2e-3\n", 0.0012);
    expect_float_literal(L"1_2.3_4\n", 12.34);
    expect_float_literal(L"1_2.3_4e+1_0\n", 123400000000.0);
    expect_float_literal(L"4.9406564584124654e-324\n",
                         std::numeric_limits<double>::denorm_min());
    expect_float_literal(
        L"1.00000000000000011102230246251565404236316680908203125\n", 1.0);
    expect_float_literal(
        L"1.00000000000000011102230246251565404236316680908203126\n",
        0x1.0000000000001p0);

    Value huge_actual = test_context.run_file(L"1e1000\n");
    ASSERT_TRUE(has_native_layout<Float>(huge_actual));
    EXPECT_TRUE(std::isinf(huge_actual.get_ptr<Float>()->value()));
    EXPECT_FALSE(std::signbit(huge_actual.get_ptr<Float>()->value()));

    Value negative_huge_actual = test_context.run_file(L"-1e1000\n");
    ASSERT_TRUE(has_native_layout<Float>(negative_huge_actual));
    EXPECT_TRUE(std::isinf(negative_huge_actual.get_ptr<Float>()->value()));
    EXPECT_TRUE(std::signbit(negative_huge_actual.get_ptr<Float>()->value()));

    Value tiny_actual = test_context.run_file(L"1e-1000\n");
    ASSERT_TRUE(has_native_layout<Float>(tiny_actual));
    EXPECT_EQ(0.0, tiny_actual.get_ptr<Float>()->value());
    EXPECT_FALSE(std::signbit(tiny_actual.get_ptr<Float>()->value()));

    Value negative_tiny_actual = test_context.run_file(L"-1e-1000\n");
    ASSERT_TRUE(has_native_layout<Float>(negative_tiny_actual));
    EXPECT_EQ(0.0, negative_tiny_actual.get_ptr<Float>()->value());
    EXPECT_TRUE(std::signbit(negative_tiny_actual.get_ptr<Float>()->value()));

    std::wstring tiny_decimal_source = L"0." + std::wstring(400, L'0') + L"1\n";
    Value tiny_decimal_actual =
        test_context.run_file(tiny_decimal_source.c_str());
    ASSERT_TRUE(has_native_layout<Float>(tiny_decimal_actual));
    EXPECT_EQ(0.0, tiny_decimal_actual.get_ptr<Float>()->value());
    EXPECT_FALSE(std::signbit(tiny_decimal_actual.get_ptr<Float>()->value()));
}

TEST(Interpreter, builtin_pow_with_modulo_rejects_binary_only_pow)
{
    expect_python_error(L"class Left:\n"
                        L"    def __pow__(self, other):\n"
                        L"        return 42\n"
                        L"pow(Left(), 3, 5)\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, power_and_unary_precedence)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
assert 2 ** -512 == 1 / (2 ** 512)
assert 2 ** +3 == 8
assert 2 ** ~1 == 0.25
assert 2 ** -+2 == 0.25
assert -2 ** 2 == -4
assert (-2) ** 2 == 4
assert 2 ** 3 ** 2 == 512
assert 2 ** -3 ** 2 == 0.001953125
assert 2 ** -2 * 4 + 1 == 2.0
True
)"));
}

TEST(Interpreter, global_reads_and_writes_widen_with_one_name)
{
    test::VmTestContext context;
    std::wstring source;
    for(int i = 0; i < 256; ++i)
        source += L"value = 1\nvalue\n";
    source += L"value = 42\nvalue\n";
    EXPECT_EQ(Value::from_smi(42), context.run_file(source.c_str()));
}

TEST(Interpreter, wide_attribute_sites_replay_after_method_replacement)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class C:
    def method(self, value): return value + 1

def f(obj, value):
)";
    for(int i = 0; i < 257; ++i)
        source += L"    obj.x = value\n    result = obj.x\n";
    source += LR"(
    del obj.x
    return obj.method(result)

obj = C()
assert f(obj, 11) == 12
assert f(obj, 19) == 20
def replacement(self, value): return value + 2
C.method = replacement
assert f(obj, 40) == 42
assert not hasattr(obj, "x")
True
)";
    EXPECT_EQ(Value::True(), context.run_file(source.c_str()));
}

TEST(Interpreter, wide_constants_in_module_names_functions_classes_and_calls)
{
    test::VmTestContext context;
    std::wstring source;
    for(int i = 0; i < 257; ++i)
        source += L"a" + std::to_wstring(i) + L" = 0\n";
    source += LR"(
a256 = "wide"
def identity(value):
    return value
class C:
    def read(self, value):
        return value
obj = C()
obj.field = identity(value=a256)
assert a0 == 0 and obj.field == "wide"
del a256
try:
    a256
    assert False
except NameError:
    pass
obj.read(value=obj.field) == "wide"
)";
    EXPECT_EQ(Value::True(), context.run_file(source.c_str()));
}

TEST(Interpreter, closure_captures_more_than_255_free_variables)
{
    test::VmTestContext context;
    std::wstring source = L"def outer():\n";
    std::wstring captured;
    for(int i = 0; i < 257; ++i)
    {
        std::wstring name = L"x" + std::to_wstring(i);
        source += L"    " + name + L" = " + std::to_wstring(1000 + i) + L"\n";
        captured += name + L", ";
    }
    source += L"    def inner(extra=42):\n"
              L"        return (" +
              captured +
              L"extra)\n"
              L"    return inner\n"
              L"values = outer()()\n"
              L"assert len(values) == 258 and values[-1] == 42\n"
              L"for i in range(257):\n"
              L"    assert values[i] == 1000 + i\n"
              L"values[256]\n";
    EXPECT_EQ(Value::from_smi(1256), context.run_file(source.c_str()));
}

TEST(Interpreter, operator_cache_widens_after_256_sites)
{
    test::VmTestContext context;
    std::wstring source;
    for(int i = 0; i < 257; ++i)
        source += L"2 ** 3\n";
    EXPECT_EQ(Value::from_smi(8), context.run_file(source.c_str()));
}

TEST(Interpreter, generated_wide_operator_retries_reflected_method)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class Left:
    def __add__(self, other):
        other.left = self
        return NotImplemented
class Right:
    def __radd__(self, other):
        assert other is self.left
        return 42
def f(a, b):
)";
    for(int i = 0; i < 256; ++i)
        source += L"    2 ** 3\n";
    source += L"    return a + b\nf(Left(), Right())\nf(Left(), Right())\n";
    EXPECT_EQ(Value::from_smi(42), context.run_file(source.c_str()));
}

TEST(Interpreter, integer_power_errors)
{
    expect_python_error(L"e = -1\n"
                        L"0 ** e\n",
                        L"ZeroDivisionError", L"zero to a negative power");
    expect_python_error(L"base = 1 << 2000\n"
                        L"e = -1\n"
                        L"base ** e\n",
                        L"OverflowError", L"int too large to convert to float");
    expect_python_error(L"pow(2, 3, 0)\n", L"ValueError",
                        L"pow() 3rd argument cannot be 0");
    expect_python_error(L"pow(2, -1, 4)\n", L"ValueError",
                        L"base is not invertible for the given modulus");
}

TEST(Interpreter, true_division_reports_zero_division)
{
    expect_python_error(L"1 / 0\n", L"ZeroDivisionError", L"division by zero");
    expect_python_error(L"1 / 0.0\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"1 / -0.0\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"(1.0).__truediv__(0.0)\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"(0.0).__rtruediv__(1.0)\n", L"ZeroDivisionError",
                        L"division by zero");
}

TEST(Interpreter, true_division_reports_unsupported_operands)
{
    expect_python_error(L"\"a\" / 1\n", L"TypeError",
                        L"unsupported operand type(s) for /");
    expect_python_error(L"1 / \"a\"\n", L"TypeError",
                        L"unsupported operand type(s) for /");
}

TEST(Interpreter, floor_division_reports_errors)
{
    expect_python_error(L"1 // 0\n", L"ZeroDivisionError", L"division by zero");
    expect_python_error(L"int('18446744073709551616') // 0\n",
                        L"ZeroDivisionError", L"division by zero");
    expect_python_error(L"1 // 0.0\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"(1.0).__floordiv__(0.0)\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"(0.0).__rfloordiv__(1.0)\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"\"a\" // 1\n", L"TypeError",
                        L"unsupported operand type(s) for //");
    expect_python_error(L"1 // \"a\"\n", L"TypeError",
                        L"unsupported operand type(s) for //");
}

TEST(Interpreter, modulo_reports_errors)
{
    expect_python_error(L"1 % 0\n", L"ZeroDivisionError", L"division by zero");
    expect_python_error(L"int('18446744073709551616') % 0\n",
                        L"ZeroDivisionError", L"division by zero");
    expect_python_error(L"1 % 0.0\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"(1.0).__mod__(0.0)\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(L"(0.0).__rmod__(1.0)\n", L"ZeroDivisionError",
                        L"division by zero");
    expect_python_error(
        L"\"a\" % 1\n", L"TypeError",
        L"not all arguments converted during string formatting");
    expect_python_error(L"1 % \"a\"\n", L"TypeError",
                        L"unsupported operand type(s) for %");
    expect_python_error(
        L"\"%9223372036854775807s\" % \"test\"\n", L"OverflowError",
        L"formatted string exceeds the 1,048,576-character limit");
}

TEST(Interpreter, arithmetic_reports_unsupported_operands)
{
    expect_python_error(L"\"a\" + 1\n", L"TypeError",
                        L"unsupported operand type(s) for +");
    expect_python_error(L"1 - \"a\"\n", L"TypeError",
                        L"unsupported operand type(s) for -");
    expect_python_error(L"\"a\" * 2\n", L"TypeError",
                        L"unsupported operand type(s) for *");
    expect_python_error(L"-\"a\"\n", L"TypeError",
                        L"unsupported operand type for unary arithmetic");
    expect_python_error(L"\"a\" < 1\n", L"TypeError",
                        L"unsupported operand type(s) for comparison");
}

TEST(Interpreter, unary_float_handler_has_registered_metadata)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"negate"));
    CodeObject *code_obj = test_context.compile_file(L"def negate(value):\n"
                                                     L"    return -value\n"
                                                     L"negate(1.5)\n"
                                                     L"negate(2.5)\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_TRUE(has_native_layout<Float>(actual));
    EXPECT_DOUBLE_EQ(-2.5, actual.get_ptr<Float>()->value());

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_FALSE(cache.trusted_handler.is_null());

    std::optional<TrustedHandlerMetadata> metadata =
        test_context.vm().trusted_handler_metadata(
            cache.trusted_handler.target(TrustedHandlerArity::Unary));
    ASSERT_TRUE(metadata.has_value());
    EXPECT_EQ(TrustedHandlerArity::Unary, metadata->arity);
    EXPECT_EQ(TrustedHandlerEffects::Allocate, metadata->effects);
    EXPECT_EQ(TrustedHandlerSemantics::Neg, metadata->semantics);
}

TEST(Interpreter, sequence_search_methods_have_local_equality_caches)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code =
        test_context.compile_file(L"class Equal:\n"
                                  L"    def __eq__(self, other):\n"
                                  L"        return True\n"
                                  L"item = Equal()\n"
                                  L"needle = Equal()\n"
                                  L"for i in range(2):\n"
                                  L"    assert [item].count(needle) == 1\n"
                                  L"    assert [item].index(needle) == 0\n"
                                  L"    assert [item].remove(needle) is None\n"
                                  L"    assert (item,).count(needle) == 1\n"
                                  L"    assert (item,).index(needle) == 0\n");
    ASSERT_FALSE(test_context.thread()
                     ->run_clovervm_code_object(code)
                     .is_exception_marker());
    Value cls = load_global_from_module_for_test(
        test_context.thread(), code,
        interned_string(test_context.thread(), L"Equal"));
    Value equality =
        load_attr(test_context.thread(), cls,
                  interned_string(test_context.thread(), L"__eq__"));
    ASSERT_TRUE(has_native_layout<Function>(equality));

    for(ClassObject *sequence_class:
        {test_context.vm().list_class(), test_context.vm().tuple_class()})
    {
        for(const wchar_t *name: {L"count", L"index", L"remove"})
        {
            if(sequence_class == test_context.vm().tuple_class() &&
               std::wcscmp(name, L"remove") == 0)
            {
                continue;
            }
            Value method = load_attr(
                test_context.thread(), Value::from_oop(sequence_class),
                interned_string(test_context.thread(), name));
            ASSERT_TRUE(has_native_layout<Function>(method));
            CodeObject *method_code =
                method.get_ptr<Function>()->code_object.extract();
            EXPECT_EQ(nullptr, method_code->trusted_handler_resolver);
            bool found_equality_cache = false;
            for(const OperatorInlineCache &cache:
                method_code->inline_caches.operator_caches)
            {
                if(cache.function == equality.get_ptr<Function>())
                {
                    found_equality_cache = true;
                    EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
                    EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
                }
            }
            EXPECT_TRUE(found_equality_cache);
        }
    }
    for(const wchar_t *name:
        {L"_clover_list_count", L"_clover_list_index", L"_clover_list_remove",
         L"_clover_tuple_count", L"_clover_tuple_index", L"_clover_sys"})
    {
        EXPECT_TRUE(
            test_context.vm()
                .global_builtins_module()
                .extract()
                ->get_own_property(interned_string(test_context.thread(), name))
                .is_not_present());
    }
}

TEST(Interpreter, sequence_search_methods_survive_builtin_rebinding)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
import builtins
List = list
Tuple = tuple
Int = int
IsInstance = isinstance
TypeErrorClass = TypeError
ValueErrorClass = ValueError

def restore():
    builtins.list = List
    builtins.tuple = Tuple
    builtins.int = Int
    builtins.isinstance = IsInstance
    builtins.TypeError = TypeErrorClass
    builtins.ValueError = ValueErrorClass

# Both normal results and helper-raised errors must use retained dependencies.
builtins.list = None
builtins.tuple = None
builtins.int = None
builtins.isinstance = None
builtins.TypeError = None
builtins.ValueError = None
try:
    for values in ([1, 2, 1], (1, 2, 1)):
        assert values.count(1) == 2
        assert values.index(1, True) == 2
        assert values.index(2, True).__class__ is Int
        try:
            values.index(9)
        except ValueErrorClass:
            pass
        else:
            raise AssertionError
        try:
            values.index(1, "bad")
        except TypeErrorClass:
            pass
        else:
            raise AssertionError
    values = [1, 2, 1]
    assert values.remove(1) is None
    assert values[0] == 2
    assert values.count(1) == 1
    try:
        values.remove(9)
    except ValueErrorClass:
        pass
    else:
        raise AssertionError
    for method in (List.count, List.index, List.remove, Tuple.count, Tuple.index):
        try:
            method(1, 1)
        except TypeErrorClass:
            pass
        else:
            raise AssertionError
finally:
    restore()
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, sequence_search_methods_survive_equality_callback_rebinding)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
import builtins
List = list
Tuple = tuple
Int = int
IsInstance = isinstance
TypeErrorClass = TypeError
ValueErrorClass = ValueError

def restore():
    builtins.list = List
    builtins.tuple = Tuple
    builtins.int = Int
    builtins.isinstance = IsInstance
    builtins.TypeError = TypeErrorClass
    builtins.ValueError = ValueErrorClass

class Rebind:
    def __init__(self, matches): self.matches = matches
    def __eq__(self, other):
        builtins.list = None
        builtins.tuple = None
        builtins.int = None
        builtins.isinstance = None
        builtins.TypeError = None
        builtins.ValueError = None
        return self.matches

match = Rebind(True)
miss = Rebind(False)
for values in ([match, match], (match, match)):
    try:
        assert values.count(42) == 2
    finally:
        restore()
    try:
        # True becomes an int index even if equality rebinds the int name.
        index = values.index(42, True)
        assert index == 1
        assert index.__class__ is Int
    finally:
        restore()
for values in ([miss], (miss,)):
    try:
        try:
            values.index(42)
        except ValueErrorClass:
            pass
        else:
            raise AssertionError
    finally:
        restore()
values = [match, 7]
try:
    assert values.remove(42) is None
    assert len(values) == 1
    assert values[0] == 7
finally:
    restore()
values = [miss]
try:
    try:
        values.remove(42)
    except ValueErrorClass:
        pass
    else:
        raise AssertionError
finally:
    restore()
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, tuple_equality_values_and_identity_shortcuts)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
import math
assert () == ()
assert not (() != ())
assert (1, "x", (2, 3)) == (1.0, "x", (2, 3))
assert not ((1, "x") != (1.0, "x"))
assert (1, 2) != (1, 3)
assert (1,) != (1, 2)
assert () != (1,)
assert not ((1,) == [1])
assert (1,) != [1]
assert tuple.__eq__((1,), [1]) is NotImplemented
assert tuple.__ne__((1,), [1]) is NotImplemented
nan = math.nan
assert (nan,) == (nan,)
assert not ((nan,) != (nan,))
class Bomb:
    def __eq__(self, other): raise AssertionError
    def __ne__(self, other): raise AssertionError
x = Bomb()
assert (x,) == (x,)
assert not ((x,) != (x,))
assert tuple.__eq__((x,), (x,)) is True
assert tuple.__ne__((x,), (x,)) is False
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, tuple_equality_callbacks_and_truthiness)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
log = []
class Element:
    def __init__(self, label, answer):
        self.label = label
        self.answer = answer
    def __eq__(self, other):
        log.append(self.label)
        return self.answer
    def __ne__(self, other): raise AssertionError("element ne called")
a = Element("first", 1)
b = Element("second", 0)
c = Element("unreached", True)
other = object()
for mode in range(2):
    log.clear()
    if mode == 0: assert not ((a, b, c) == (other, other, other))
    else: assert (a, b, c) != (other, other, other)
    assert len(log) == 2
    assert log[0] == "first"
    assert log[1] == "second"
log.clear()
assert (a,) != (other, other)
assert len(log) == 1
class Raises:
    def __eq__(self, other): raise ValueError("element equality")
for mode in range(2):
    try:
        if mode == 0: (Raises(),) == (other, other)
        else: (Raises(),) != (other, other)
    except ValueError as e: assert str(e) == "element equality"
    else: raise AssertionError
class BadTruth:
    def __bool__(self): raise ValueError("custom truthiness")
class BadElement:
    def __eq__(self, other): return BadTruth()
try: (BadElement(),) != (other,)
except ValueError as e: assert str(e) == "custom truthiness"
else: raise AssertionError
class Reflected:
    def __eq__(self, other): return "reflected equality"
    def __ne__(self, other): return "reflected inequality"
assert (() == Reflected()) == "reflected equality"
assert (() != Reflected()) == "reflected inequality"
class Declines:
    def __eq__(self, other): return NotImplemented
assert (Declines(),) != (Declines(),)
class Reentrant:
    def __eq__(self, other): return (1, (2,)) == (1.0, (2.0,))
assert (Reentrant(),) == (other,)
for answer in (None, False, 0, 0.0):
    assert (Element("false", answer),) != (other,)
for answer in (True, 1, -1, 1.0):
    assert (Element("true", answer),) == (other,)
for answer in ("", [], ()):
    assert (Element("false container", answer),) != (other,)
assert (Element("true bigint", 2**100),) == (other,)
left = None
right = None
class DropsReferences:
    def __eq__(self, other):
        global left, right
        left = None
        right = None
        return (1, (2,)) == (1.0, (2.0,))
left = (DropsReferences(), 7)
right = (object(), 7.0)
assert left == right
assert left is None
assert right is None
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_equality_values_callbacks_and_subclasses)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
import math
assert [] == []
assert not ([] != [])
assert [1, "x", [2, 3]] == [1.0, "x", [2, 3]]
assert [1, 2] != [1, 3]
assert [1] != [1, 2]
assert not ([1] == (1,))
assert [1] != (1,)
assert list.__eq__([1], (1,)) is NotImplemented
assert list.__ne__([1], (1,)) is NotImplemented
nan = math.nan
assert [nan] == [nan]
class Bomb:
    def __eq__(self, other): raise AssertionError
    def __ne__(self, other): raise AssertionError
x = Bomb()
assert [x] == [x]
assert not ([x] != [x])
assert [x] != [object(), object()]
assert not ([x] == [object(), object()])
log = []
class Element:
    def __init__(self, label, answer):
        self.label = label
        self.answer = answer
    def __eq__(self, other):
        log.append(self.label)
        return self.answer
    def __ne__(self, other): raise AssertionError
for mode in range(2):
    log.clear()
    left = [Element("first", 1), Element("second", 0), Bomb()]
    right = [object(), object(), object()]
    if mode == 0: assert not (left == right)
    else: assert left != right
    assert log == ["first", "second"]
class Raises:
    def __eq__(self, other): raise ValueError("list equality")
for mode in range(2):
    try:
        if mode == 0: [Raises()] == [object()]
        else: [Raises()] != [object()]
    except ValueError as e: assert str(e) == "list equality"
    else: raise AssertionError
class CustomTruth:
    def __bool__(self): raise ValueError("list truthiness")
class TruthElement:
    def __eq__(self, other): return CustomTruth()
try: [TruthElement()] == [object()]
except ValueError as e: assert str(e) == "list truthiness"
else: raise AssertionError
class Reflected:
    def __eq__(self, other): return "reflected equality"
    def __ne__(self, other): return "reflected inequality"
assert ([] == Reflected()) == "reflected equality"
assert ([] != Reflected()) == "reflected inequality"
class Plain(list):
    def __len__(self): raise AssertionError
    def __getitem__(self, i): raise AssertionError
    def __iter__(self): raise AssertionError
class Derived(Plain):
    def __eq__(self, other): return "derived equality"
    def __ne__(self, other): return "derived inequality"
class OnlyEq(Plain):
    def __eq__(self, other): return False
plain = Plain([1, 2])
derived = Derived([1, 2])
only_eq = OnlyEq([1, 2])
assert plain == [1, 2]
assert not (plain != [1, 2])
assert list.__eq__(derived, plain) is True
assert list.__ne__(derived, plain) is False
assert (plain == derived) == "derived equality"
assert (plain != derived) == "derived inequality"
assert not (only_eq == plain)
assert not (only_eq != plain)
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_equality_mutation_and_reference_lifetime)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
left = []
right = []
class Clear:
    def __init__(self, answer): self.answer = answer
    def __eq__(self, other):
        left.clear()
        right.clear()
        return self.answer
for answer in (True, False):
    for mode in range(2):
        left = [Clear(answer), 1]
        right = [object(), 2]
        if mode == 0: assert left == right
        else: assert not (left != right)
        assert left == []
        assert right == []
class ClearOne:
    def __eq__(self, other):
        left.clear()
        return True
left = [ClearOne()]
right = [object()]
assert left != right
class Grow:
    def __eq__(self, other):
        left.append(1)
        right.append(2)
        return True
left = [Grow()]
right = [object()]
assert left != right
class Replace:
    def __eq__(self, other):
        left[1] = 7
        right[1] = 7.0
        return True
left = [Replace(), 1]
right = [object(), 2]
assert left == right
class Delete:
    def __eq__(self, other):
        del left[0]
        del right[0]
        return True
left = [Delete(), 1]
right = [object(), 2]
assert left == right
class DropOwners:
    def __eq__(self, other):
        global left, right
        left = None
        right = None
        return [1, [2]] == [1.0, [2.0]]
left = [DropOwners(), 3]
right = [object(), 3.0]
assert left == right
assert left is None
assert right is None
# Both removed elements remain alive until the callback finishes.
class Retain:
    def __init__(self): self.value = 9
    def __eq__(self, other):
        left.clear()
        right.clear()
        assert self.value == 9
        assert other.value == 9
        return True
left = [Retain()]
right = [Retain()]
assert left == right
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_equality_survives_callback_rebinding)
{
    expect_python_error(L"list.__eq__(1, ())\n", L"TypeError",
                        L"list.__eq__ expects a list receiver");
    expect_python_error(L"list.__ne__(1, ())\n", L"TypeError",
                        L"list.__ne__ expects a list receiver");
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
import builtins
list_type = list
type_error = TypeError
not_implemented = NotImplemented
original_isinstance = isinstance
class Rebind:
    def __eq__(self, other):
        builtins.list = None
        builtins.isinstance = None
        builtins.TypeError = None
        builtins.NotImplemented = None
        return True
try:
    assert [Rebind(), 1] == [object(), 1.0]
    assert not ([Rebind(), 1] != [object(), 1.0])
    assert list_type.__eq__([], ()) is not_implemented
    assert list_type.__ne__([], ()) is not_implemented
    for method in (list_type.__eq__, list_type.__ne__):
        try: method(1, ())
        except type_error: pass
        else: raise AssertionError
finally:
    builtins.list = list_type
    builtins.isinstance = original_isinstance
    builtins.TypeError = type_error
    builtins.NotImplemented = not_implemented
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_equality_methods_have_warmed_element_caches)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Value result = context.run_file(LR"py(
class Element:
    def __eq__(self, other): return True
left = [Element()]
right = [Element()]
for i in range(4):
    assert left == right
    assert not (left != right)
def replacement(self, other): return False
Element.__eq__ = replacement
assert left != right
assert not (left == right)
)py");
    ASSERT_FALSE(result.is_exception_marker());
    Value equality =
        load_attr(context.thread(), Value::from_oop(context.vm().list_class()),
                  interned_string(context.thread(), L"__eq__"));
    ASSERT_TRUE(has_native_layout<Function>(equality));
    CodeObject *code = equality.get_ptr<Function>()->code_object.extract();
    EXPECT_EQ(nullptr, code->trusted_handler_resolver);
    bool found_element_cache = false;
    for(const OperatorInlineCache &cache: code->inline_caches.operator_caches)
    {
        if(cache.function != nullptr)
        {
            found_element_cache = true;
            EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
            EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
        }
    }
    EXPECT_TRUE(found_element_cache);
    for(const wchar_t *name: {L"_clover_list_eq", L"_clover_list_ne"})
    {
        EXPECT_TRUE(
            context.vm()
                .global_builtins_module()
                .extract()
                ->get_own_property(interned_string(context.thread(), name))
                .is_not_present());
    }
}

TEST(Interpreter, tuple_equality_survives_callback_rebinding)
{
    expect_python_error(L"tuple.__eq__(1, ())\n", L"TypeError",
                        L"tuple.__eq__ expects a tuple receiver");
    expect_python_error(L"tuple.__ne__(1, ())\n", L"TypeError",
                        L"tuple.__ne__ expects a tuple receiver");
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
import builtins
tuple_type = tuple
type_error = TypeError
not_implemented = NotImplemented
original_isinstance = isinstance
class Rebind:
    def __eq__(self, other):
        builtins.tuple = None
        builtins.isinstance = None
        builtins.TypeError = None
        builtins.NotImplemented = None
        return True
try:
    assert (Rebind(), 1) == (object(), 1.0)
    assert not ((Rebind(), 1) != (object(), 1.0))
    assert tuple_type.__eq__((), []) is not_implemented
    assert tuple_type.__ne__((), []) is not_implemented
    for method in (tuple_type.__eq__, tuple_type.__ne__):
        try: method(1, ())
        except type_error: pass
        else: raise AssertionError
finally:
    builtins.tuple = tuple_type
    builtins.isinstance = original_isinstance
    builtins.TypeError = type_error
    builtins.NotImplemented = not_implemented
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, tuple_equality_methods_have_warmed_element_caches)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Value result = context.run_file(LR"py(
class Element:
    def __eq__(self, other): return True
left = (Element(),)
right = (Element(),)
for i in range(4):
    assert left == right
    assert not (left != right)
def replacement(self, other): return False
Element.__eq__ = replacement
assert left != right
assert not (left == right)
)py");
    ASSERT_FALSE(result.is_exception_marker());
    Value equality =
        load_attr(context.thread(), Value::from_oop(context.vm().tuple_class()),
                  interned_string(context.thread(), L"__eq__"));
    ASSERT_TRUE(has_native_layout<Function>(equality));
    CodeObject *code = equality.get_ptr<Function>()->code_object.extract();
    EXPECT_EQ(nullptr, code->trusted_handler_resolver);
    bool found_element_cache = false;
    for(const OperatorInlineCache &cache: code->inline_caches.operator_caches)
    {
        if(cache.function != nullptr)
        {
            found_element_cache = true;
            EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
            EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
        }
    }
    EXPECT_TRUE(found_element_cache);
    for(const wchar_t *name: {L"_clover_tuple_eq", L"_clover_tuple_ne"})
    {
        EXPECT_TRUE(
            context.vm()
                .global_builtins_module()
                .extract()
                ->get_own_property(interned_string(context.thread(), name))
                .is_not_present());
    }
}

TEST(Interpreter, tuple_equality_subclasses_preserve_payload_and_dispatch)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *classes = context.compile_file(LR"py(
class Plain(tuple):
    def __len__(self): raise AssertionError
    def __getitem__(self, index): raise AssertionError
    def __iter__(self): raise AssertionError
class Derived(Plain):
    def __eq__(self, other): return "derived equality"
    def __ne__(self, other): return "derived inequality"
class OnlyEq(Plain):
    def __eq__(self, other): return False
)py");
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(classes)
                     .is_exception_marker());
    StackRoot<Value> values[] = {{context.thread(), Value::None()},
                                 {context.thread(), Value::None()},
                                 {context.thread(), Value::None()}};
    const wchar_t *class_names[] = {L"Plain", L"Derived", L"OnlyEq"};
    for(size_t idx = 0; idx < 3; ++idx)
    {
        Value cls = load_global_from_module_for_test(
            context.thread(), classes,
            interned_string(context.thread(), class_names[idx]));
        ASSERT_TRUE(has_native_layout<ClassObject>(cls));
        auto tuple = context.thread()->make_internal_value<Tuple>(
            cls.get_ptr<ClassObject>(), 2);
        tuple.extract()->initialize_item_unchecked(context.thread(), 0,
                                                   Value::from_smi(1));
        tuple.extract()->initialize_item_unchecked(context.thread(), 1,
                                                   Value::from_smi(2));
        values[idx] = tuple.raw_value();
    }
    CodeObject *checks = context.compile_file(LR"py(
assert plain == (1, 2)
assert not (plain != (1, 2))
assert tuple.__eq__(derived, plain) is True
assert tuple.__ne__(derived, plain) is False
assert (plain == derived) == "derived equality"
assert (plain != derived) == "derived inequality"
assert not (only_eq == plain)
assert not (only_eq != plain)
assert tuple.__eq__(only_eq, plain) is True
assert tuple.__ne__(only_eq, plain) is False
def replacement(self, other): return "changed equality"
plain.__class__.__eq__ = replacement
assert (plain == (1, 2)) == "changed equality"
assert not (plain != (1, 2))
del plain.__class__.__eq__
assert plain == (1, 2)
)py");
    const wchar_t *value_names[] = {L"plain", L"derived", L"only_eq"};
    for(size_t idx = 0; idx < 3; ++idx)
    {
        store_global_to_module_for_test(context, checks, value_names[idx],
                                        values[idx].value());
    }
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(checks)
                     .is_exception_marker());
}

TEST(Interpreter, sequence_search_methods_bypass_subclass_storage_overrides)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *classes =
        test_context.compile_file(L"class HostileList(list):\n"
                                  L"    def __len__(self):\n"
                                  L"        raise AssertionError\n"
                                  L"    def __getitem__(self, index):\n"
                                  L"        raise AssertionError\n"
                                  L"    def __iter__(self):\n"
                                  L"        raise AssertionError\n"
                                  L"    def __delitem__(self, index):\n"
                                  L"        raise AssertionError\n"
                                  L"class HostileTuple(tuple):\n"
                                  L"    def __len__(self):\n"
                                  L"        raise AssertionError\n"
                                  L"    def __getitem__(self, index):\n"
                                  L"        raise AssertionError\n"
                                  L"    def __iter__(self):\n"
                                  L"        raise AssertionError\n");
    ASSERT_FALSE(test_context.thread()
                     ->run_clovervm_code_object(classes)
                     .is_exception_marker());
    Value list_class = load_global_from_module_for_test(
        test_context.thread(), classes,
        interned_string(test_context.thread(), L"HostileList"));
    Value tuple_class = load_global_from_module_for_test(
        test_context.thread(), classes,
        interned_string(test_context.thread(), L"HostileTuple"));
    ASSERT_TRUE(has_native_layout<ClassObject>(list_class));
    ASSERT_TRUE(has_native_layout<ClassObject>(tuple_class));
    StackRoot<TValue<ClassObject>> native_list_class(
        test_context.thread(),
        TValue<ClassObject>::from_value_assumed(list_class));
    StackRoot<TValue<ClassObject>> native_tuple_class(
        test_context.thread(),
        TValue<ClassObject>::from_value_assumed(tuple_class));
    EXPECT_EQ(NativeLayoutId::List,
              native_list_class.extract()->instance_native_layout_id());
    EXPECT_EQ(NativeLayoutId::Tuple,
              native_tuple_class.extract()->instance_native_layout_id());
    EXPECT_EQ(0u,
              native_list_class.extract()->get_instance_inline_slot_capacity());
    EXPECT_EQ(
        0u, native_tuple_class.extract()->get_instance_inline_slot_capacity());
    StackRoot<TValue<List>> list(
        test_context.thread(), test_context.thread()->make_internal_value<List>(
                                   native_list_class.extract()));
    list.extract()->append(test_context.thread(), Value::from_smi(7));
    list.extract()->append(test_context.thread(), Value::from_smi(8));
    StackRoot<TValue<Tuple>> tuple(
        test_context.thread(),
        test_context.thread()->make_internal_value<Tuple>(
            native_tuple_class.extract(), 2));
    tuple.extract()->initialize_item_unchecked(test_context.thread(), 0,
                                               Value::from_smi(7));
    tuple.extract()->initialize_item_unchecked(test_context.thread(), 1,
                                               Value::from_smi(8));
    CodeObject *checks =
        test_context.compile_file(L"assert xs.count(7.0) == 1\n"
                                  L"assert xs.index(8.0) == 1\n"
                                  L"assert xs.remove(7.0) is None\n"
                                  L"assert list.__len__(xs) == 1\n"
                                  L"assert list.__getitem__(xs, 0) == 8\n"
                                  L"assert ys.count(7.0) == 1\n"
                                  L"assert ys.index(8.0) == 1\n");
    store_global_to_module_for_test(test_context, checks, L"xs", list.value());
    store_global_to_module_for_test(test_context, checks, L"ys", tuple.value());
    ASSERT_FALSE(test_context.thread()
                     ->run_clovervm_code_object(checks)
                     .is_exception_marker());
}

TEST(Interpreter, builtin_abs_caches_trusted_unary_handlers)
{
    for(const wchar_t *source:
        {L"abs(-(10**30))\nabs(-(10**31))\n", L"abs(-1.5)\nabs(-2.5)\n"})
    {
        SCOPED_TRACE(source);
        test::VmTestContext test_context;
        ThreadState::ActivationScope activation_scope(test_context.thread());
        Value actual = test_context.run_file(source);
        ASSERT_FALSE(actual.is_exception_marker());

        Value abs_function = test_context.vm()
                                 .global_builtins_module()
                                 .extract()
                                 ->get_own_property(interned_string(
                                     test_context.thread(), L"abs"));
        ASSERT_TRUE(has_native_layout<Function>(abs_function));
        CodeObject *abs_code =
            abs_function.get_ptr<Function>()->code_object.extract();
        ASSERT_EQ(1u, abs_code->inline_caches.operator_caches.size());
        const OperatorInlineCache &cache =
            abs_code->inline_caches.operator_caches[0];
        ASSERT_FALSE(cache.trusted_handler.is_null());

        std::optional<TrustedHandlerMetadata> metadata =
            test_context.vm().trusted_handler_metadata(
                cache.trusted_handler.target(TrustedHandlerArity::Unary));
        ASSERT_TRUE(metadata.has_value());
        EXPECT_EQ(TrustedHandlerArity::Unary, metadata->arity);
        EXPECT_TRUE(has_trusted_handler_effects(
            metadata->effects, TrustedHandlerEffects::Allocate));
        EXPECT_EQ(TrustedHandlerSemantics::Generic, metadata->semantics);
    }
}

TEST(Interpreter, int_abs_resolver_selects_trusted_smi_and_bool_handlers)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value method = load_attr(
        test_context.thread(), Value::from_oop(test_context.vm().int_class()),
        interned_string(test_context.thread(), L"__abs__"));
    ASSERT_TRUE(has_native_layout<Function>(method));
    CodeObject *method_code = method.get_ptr<Function>()->code_object.extract();
    ASSERT_NE(nullptr, method_code->trusted_handler_resolver);
    for(Value value: {Value::from_smi(-3), Value::True(), Value::False()})
    {
        TrustedResolution resolution = method_code->trusted_handler_resolver(
            &test_context.vm(), ShapeKey::from_value(value),
            ShapeKey::from_value(Value::not_present()),
            TrustedHandlerOperandOrder::Normal, TrustedHandlerArity::Unary);
        ASSERT_TRUE(resolution.has_trusted_handler());
        EXPECT_EQ(TrustedHandlerArity::Unary, resolution.arity);
        Value result = resolution.unary(test_context.thread(), value);
        EXPECT_EQ(value.is_smi() ? Value::from_smi(3)
                                 : Value::from_smi(value == Value::True()),
                  result);
        ASSERT_TRUE(test_context.vm()
                        .trusted_handler_metadata(
                            erase_trusted_handler_target(resolution.unary))
                        .has_value());
    }
}

TEST(Interpreter, unary_positive_float_preserves_exact_identity)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"positive"));
    CodeObject *code_obj =
        test_context.compile_file(L"def positive(value):\n"
                                  L"    return +value\n"
                                  L"value = 4.5\n"
                                  L"assert positive(value) is value\n"
                                  L"assert positive(value) is value\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_FALSE(actual.is_exception_marker());

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_FALSE(cache.trusted_handler.is_null());

    std::optional<TrustedHandlerMetadata> metadata =
        test_context.vm().trusted_handler_metadata(
            cache.trusted_handler.target(TrustedHandlerArity::Unary));
    ASSERT_TRUE(metadata.has_value());
    EXPECT_EQ(TrustedHandlerArity::Unary, metadata->arity);
    EXPECT_EQ(TrustedHandlerEffects::None, metadata->effects);
    EXPECT_EQ(TrustedHandlerSemantics::Pos, metadata->semantics);
}

TEST(Interpreter, membership_fallback_does_not_index_when_iter_exists)
{
    expect_python_error(L"class Sequence:\n"
                        L"    def __iter__(self):\n"
                        L"        raise ValueError\n"
                        L"    def __getitem__(self, idx):\n"
                        L"        return 'needle'\n"
                        L"'needle' in Sequence()\n",
                        L"ValueError", L"");
}

TEST(Interpreter,
     membership_cache_tracks_needle_shape_and_container_lookup_validity)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"contains"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Container:\n"
                                  L"    def __contains__(self, item):\n"
                                  L"        return True\n"
                                  L"def contains(container, needle):\n"
                                  L"    return needle in container\n"
                                  L"container = Container()\n"
                                  L"contains(container, 1)\n"
                                  L"contains(container, 'needle')\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::True(), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(2u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.function);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    EXPECT_EQ(nullptr, cache.operand_lookup_validity_cells[1]);
    EXPECT_EQ(
        ShapeKey::from_value(test_context.vm()
                                 .get_or_create_interned_string_value(L"needle")
                                 .raw_value()),
        cache.operand_shape_keys[1]);
}

TEST(Interpreter, membership_converts_string_contains_results)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(),
              context.run_file(L"class Container:\n"
                               L"    def __contains__(self, item):\n"
                               L"        return 'yes'\n"
                               L"1 in Container()\n"));
}

TEST(Interpreter, native_string_contains_rejects_non_string_needle)
{
    expect_python_error(L"'abc'.__contains__(1)\n", L"TypeError",
                        L"'in <string>' requires string as left operand");
}

TEST(Interpreter, sequence_membership_caches_trusted_handlers)
{
    for(const wchar_t *source:
        {L"def check(a, x): return x in a\ncheck([1], 1)\ncheck([1], 2)\n",
         L"def check(a, x): return x in a\ncheck((1,), 1)\ncheck((1,), 2)\n"})
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation(context.thread());
        Value function = make_test_function(context, L"check", source);
        CodeObject *code =
            native_cast<Function>(function)->code_object.extract();
        ASSERT_FALSE(code->inline_caches.operator_caches.empty());
        const auto &cache = code->inline_caches.operator_caches[0];
        EXPECT_FALSE(cache.trusted_handler.is_null());
        EXPECT_EQ(nullptr, cache.function);
        EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
        EXPECT_EQ(nullptr, cache.operand_lookup_validity_cells[1]);
    }
}

TEST(Interpreter, native_contains_membership_uses_trusted_handler)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> dict_function_name(
        test_context.vm().get_or_create_interned_string_value(
            L"dict_contains"));
    CodeObject *dict_code =
        test_context.compile_file(L"def dict_contains(container, needle):\n"
                                  L"    return needle in container\n"
                                  L"d = {'x': 1}\n"
                                  L"dict_contains(d, 'x')\n"
                                  L"dict_contains(d, 'y')\n");
    EXPECT_EQ(Value::False(),
              test_context.thread()->run_clovervm_code_object(dict_code));

    Value dict_function_value = load_global_from_module_for_test(
        test_context.thread(), dict_code, dict_function_name);
    ASSERT_TRUE(has_native_layout<Function>(dict_function_value));
    CodeObject *dict_function_code =
        native_cast<Function>(dict_function_value)->code_object.extract();
    ASSERT_EQ(2u, dict_function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &dict_cache =
        dict_function_code->inline_caches.operator_caches[0];
    EXPECT_FALSE(dict_cache.trusted_handler.is_null());
    EXPECT_EQ(nullptr, dict_cache.function);
    EXPECT_NE(nullptr, dict_cache.operand_lookup_validity_cells[0]);
    EXPECT_EQ(nullptr, dict_cache.operand_lookup_validity_cells[1]);

    TValue<String> str_function_name(
        test_context.vm().get_or_create_interned_string_value(L"str_contains"));
    CodeObject *str_code =
        test_context.compile_file(L"def str_contains(container, needle):\n"
                                  L"    return needle in container\n"
                                  L"str_contains('abc', 'b')\n"
                                  L"str_contains('abc', 1)\n");
    EXPECT_TRUE(test_context.thread()
                    ->run_clovervm_code_object(str_code)
                    .is_exception_marker());
    expect_thread_python_error(
        test_context.thread(), L"TypeError",
        L"'in <string>' requires string as left operand");

    Value str_function_value = load_global_from_module_for_test(
        test_context.thread(), str_code, str_function_name);
    ASSERT_TRUE(has_native_layout<Function>(str_function_value));
    CodeObject *str_function_code =
        native_cast<Function>(str_function_value)->code_object.extract();
    ASSERT_EQ(2u, str_function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &str_cache =
        str_function_code->inline_caches.operator_caches[0];
    EXPECT_FALSE(str_cache.trusted_handler.is_null());
    EXPECT_EQ(nullptr, str_cache.function);
    EXPECT_NE(nullptr, str_cache.operand_lookup_validity_cells[0]);
    EXPECT_EQ(nullptr, str_cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, operator_add_walk_uses_arithmetic_reflected_priority)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> left_name(
        test_context.vm().get_or_create_interned_string_value(L"left"));
    TValue<String> right_name(
        test_context.vm().get_or_create_interned_string_value(L"right"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Base:\n"
                                  L"    def __add__(self, other):\n"
                                  L"        return 3\n"
                                  L"class Derived(Base):\n"
                                  L"    def __radd__(self, other):\n"
                                  L"        return 7\n"
                                  L"left = Base()\n"
                                  L"right = Derived()\n");
    Value run_result =
        test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_FALSE(run_result.is_exception_marker());

    Value left = load_global_from_module_for_test(test_context.thread(),
                                                  code_obj, left_name);
    Value right = load_global_from_module_for_test(test_context.thread(),
                                                   code_obj, right_name);

    OperatorWalkDescriptor descriptor =
        walk_operator_table<NotImplementedPolicy::ContinueWalk>(
            test_context.thread(), OperatorDispatchTableId::Add, 0,
            OperatorCacheability::Uncacheable, left, right,
            Value::not_present());

    ASSERT_EQ(OperatorWalkStatus::CallUntrustedFunction, descriptor.status);
    EXPECT_EQ(OperatorStepAction::CallBinaryReflected, descriptor.action);
    EXPECT_EQ(1u, descriptor.resume_index);
    ASSERT_NE(nullptr, descriptor.cache_entry.function);
    EXPECT_TRUE(descriptor.cache_entry.reflected_untrusted_call);
}

TEST(Interpreter, operator_dispatch_tables_include_unary_and_binary_arithmetic)
{
    test::VmTestContext test_context;

    auto expect_binary_table = [&](OperatorDispatchTableId table_id) {
        const OperatorDispatchTable &table =
            test_context.vm().operator_dispatch_table(table_id);
        ASSERT_EQ(6, table.n_steps);
        EXPECT_EQ(OperatorStepAction::CallBinaryReflected,
                  table.step(0).action);
        EXPECT_NE(nullptr, table.step(0).dunder_name);
        EXPECT_EQ(OperatorStepApplicability::IfArithmeticReflectedPriority,
                  table.step(0).applicability);
        EXPECT_EQ(2, table.step(0).else_skip);
        EXPECT_EQ(OperatorStepAction::CallBinary, table.step(1).action);
        EXPECT_NE(nullptr, table.step(1).dunder_name);
        EXPECT_EQ(OperatorStepAction::RaiseUnsupported, table.step(2).action);
        EXPECT_EQ(OperatorStepAction::CallBinary, table.step(3).action);
        EXPECT_NE(nullptr, table.step(3).dunder_name);
        EXPECT_EQ(OperatorStepAction::CallBinaryReflected,
                  table.step(4).action);
        EXPECT_NE(nullptr, table.step(4).dunder_name);
        EXPECT_EQ(
            OperatorStepApplicability::IfMethodFoundAndOperands01TypesDiffer,
            table.step(4).applicability);
        EXPECT_EQ(OperatorStepAction::RaiseUnsupported, table.step(5).action);
    };

    expect_binary_table(OperatorDispatchTableId::Add);
    expect_binary_table(OperatorDispatchTableId::Sub);
    expect_binary_table(OperatorDispatchTableId::Mul);
    expect_binary_table(OperatorDispatchTableId::MatMul);
    expect_binary_table(OperatorDispatchTableId::BinaryPow);
    expect_binary_table(OperatorDispatchTableId::TrueDiv);
    expect_binary_table(OperatorDispatchTableId::FloorDiv);
    expect_binary_table(OperatorDispatchTableId::Mod);
    expect_binary_table(OperatorDispatchTableId::LShift);
    expect_binary_table(OperatorDispatchTableId::RShift);
    expect_binary_table(OperatorDispatchTableId::And);
    expect_binary_table(OperatorDispatchTableId::Xor);
    expect_binary_table(OperatorDispatchTableId::Or);

    {
        const OperatorDispatchTable &table =
            test_context.vm().operator_dispatch_table(
                OperatorDispatchTableId::TernaryPow);
        ASSERT_EQ(6, table.n_steps);
        EXPECT_EQ(OperatorStepAction::CallTernaryReflected,
                  table.step(0).action);
        EXPECT_NE(nullptr, table.step(0).dunder_name);
        EXPECT_EQ(OperatorStepApplicability::IfArithmeticReflectedPriority,
                  table.step(0).applicability);
        EXPECT_EQ(2, table.step(0).else_skip);
        EXPECT_EQ(OperatorStepAction::CallTernary, table.step(1).action);
        EXPECT_NE(nullptr, table.step(1).dunder_name);
        EXPECT_EQ(OperatorStepAction::RaiseUnsupported, table.step(2).action);
        EXPECT_EQ(OperatorStepAction::CallTernary, table.step(3).action);
        EXPECT_NE(nullptr, table.step(3).dunder_name);
        EXPECT_EQ(OperatorStepAction::CallTernaryReflected,
                  table.step(4).action);
        EXPECT_NE(nullptr, table.step(4).dunder_name);
        EXPECT_EQ(
            OperatorStepApplicability::IfMethodFoundAndOperands01TypesDiffer,
            table.step(4).applicability);
        EXPECT_EQ(OperatorStepAction::RaiseUnsupported, table.step(5).action);
    }

    auto expect_unary_table = [&](OperatorDispatchTableId table_id) {
        const OperatorDispatchTable &table =
            test_context.vm().operator_dispatch_table(table_id);
        ASSERT_EQ(2, table.n_steps);
        EXPECT_EQ(OperatorStepAction::CallUnary, table.step(0).action);
        EXPECT_NE(nullptr, table.step(0).dunder_name);
        EXPECT_EQ(OperatorStepApplicability::IfMethodFound,
                  table.step(0).applicability);
        EXPECT_EQ(OperatorStepAction::RaiseUnsupported, table.step(1).action);
    };

    expect_unary_table(OperatorDispatchTableId::Neg);
    expect_unary_table(OperatorDispatchTableId::Pos);
    expect_unary_table(OperatorDispatchTableId::Invert);

    auto expect_receiver_binary_table = [&](OperatorDispatchTableId table_id) {
        const OperatorDispatchTable &table =
            test_context.vm().operator_dispatch_table(table_id);
        ASSERT_EQ(2, table.n_steps);
        EXPECT_EQ(OperatorStepAction::CallBinary, table.step(0).action);
        EXPECT_NE(nullptr, table.step(0).dunder_name);
        EXPECT_EQ(OperatorStepApplicability::IfMethodFound,
                  table.step(0).applicability);
        EXPECT_EQ(OperatorStepAction::RaiseUnsupported, table.step(1).action);
    };

    expect_receiver_binary_table(OperatorDispatchTableId::GetItem);
    expect_receiver_binary_table(OperatorDispatchTableId::DelItem);

    {
        const OperatorDispatchTable &table =
            test_context.vm().operator_dispatch_table(
                OperatorDispatchTableId::SetItem);
        ASSERT_EQ(2, table.n_steps);
        EXPECT_EQ(OperatorStepAction::CallTernary, table.step(0).action);
        EXPECT_NE(nullptr, table.step(0).dunder_name);
        EXPECT_EQ(OperatorStepApplicability::IfMethodFound,
                  table.step(0).applicability);
        EXPECT_EQ(OperatorStepAction::RaiseUnsupported, table.step(1).action);
    }
}

TEST(Interpreter, operator_add_walk_uses_reflected_fallback_for_different_types)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> left_name(
        test_context.vm().get_or_create_interned_string_value(L"left"));
    TValue<String> right_name(
        test_context.vm().get_or_create_interned_string_value(L"right"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Left:\n"
                                  L"    def __add__(self, other):\n"
                                  L"        return NotImplemented\n"
                                  L"class Right:\n"
                                  L"    def __radd__(self, other):\n"
                                  L"        return 7\n"
                                  L"left = Left()\n"
                                  L"right = Right()\n");
    Value run_result =
        test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_FALSE(run_result.is_exception_marker());

    Value left = load_global_from_module_for_test(test_context.thread(),
                                                  code_obj, left_name);
    Value right = load_global_from_module_for_test(test_context.thread(),
                                                   code_obj, right_name);

    OperatorWalkDescriptor descriptor =
        walk_operator_table<NotImplementedPolicy::ContinueWalk>(
            test_context.thread(), OperatorDispatchTableId::Add, 4,
            OperatorCacheability::Uncacheable, left, right,
            Value::not_present());

    ASSERT_EQ(OperatorWalkStatus::CallUntrustedFunction, descriptor.status);
    EXPECT_EQ(OperatorStepAction::CallBinaryReflected, descriptor.action);
    EXPECT_EQ(5u, descriptor.resume_index);
    ASSERT_NE(nullptr, descriptor.cache_entry.function);
    EXPECT_TRUE(descriptor.cache_entry.reflected_untrusted_call);
}

TEST(Interpreter, operator_matmul_unsupported_operands_raise)
{
    expect_python_error(L"1 @ 2\n", L"TypeError",
                        L"unsupported operand type(s) for @");
}

TEST(Interpreter, operator_add_dispatch_python_cache_hit)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"add"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Addable:\n"
                                  L"    def __init__(self, value):\n"
                                  L"        self.value = value\n"
                                  L"    def __add__(self, other):\n"
                                  L"        return self.value + other\n"
                                  L"def add(left, right):\n"
                                  L"    return left + right\n"
                                  L"left = Addable(10)\n"
                                  L"add(left, 1)\n"
                                  L"add(left, 2)\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(12), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.function);
    EXPECT_FALSE(cache.reflected_untrusted_call);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, operator_add_dispatch_reflected_subclass_python_cache_hit)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"add"));
    CodeObject *code_obj = test_context.compile_file(
        L"class Base:\n"
        L"    def __add__(self, other):\n"
        L"        return 3\n"
        L"class Derived(Base):\n"
        L"    def __init__(self):\n"
        L"        self.marker = 7\n"
        L"    def __radd__(self, other):\n"
        L"        return self.marker\n"
        L"def add(left, right):\n"
        L"    return left + right\n"
        L"left = Base()\n"
        L"right = Derived()\n"
        L"add(left, right) * 10 + add(left, right)\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(77), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.function);
    EXPECT_TRUE(cache.reflected_untrusted_call);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, operator_add_dispatch_trusted_str_handler_cache_hit)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"add"));
    CodeObject *code_obj =
        test_context.compile_file(L"def add(left, right):\n"
                                  L"    return left + right\n"
                                  L"add('a', 'b')\n"
                                  L"add('c', 'd')\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_TRUE(has_native_layout<String>(actual));
    EXPECT_STREQ(L"cd",
                 string_as_wchar_t(TValue<String>::from_value_assumed(actual)));

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    EXPECT_FALSE(cache.trusted_handler.is_null());
    EXPECT_EQ(nullptr, cache.function);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, operator_add_dispatch_reflected_float_trusted_cache_hit)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"add"));
    CodeObject *code_obj =
        test_context.compile_file(L"def add(left, right):\n"
                                  L"    return left + right\n"
                                  L"add(1, 1.5)\n"
                                  L"add(2, 1.5)\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_TRUE(has_native_layout<Float>(actual));
    EXPECT_DOUBLE_EQ(3.5, actual.get_ptr<Float>()->value());

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    EXPECT_FALSE(cache.trusted_handler.is_null());
    EXPECT_EQ(nullptr, cache.function);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, operator_dispatch_trusted_bigint_arithmetic_cache_hit)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    CodeObject *code_obj =
        test_context.compile_file(L"big = int('288230376151711744')\n"
                                  L"def add(left, right):\n"
                                  L"    return left + right\n"
                                  L"def sub(left, right):\n"
                                  L"    return left - right\n"
                                  L"def mul(left, right):\n"
                                  L"    return left * right\n"
                                  L"add(big, 1)\n"
                                  L"add(big, 2)\n"
                                  L"sub(big, 1)\n"
                                  L"sub(big, 2)\n"
                                  L"mul(big, -1)\n"
                                  L"str(mul(big, -2))\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    expect_string_value(actual, L"-576460752303423488");

    auto expect_trusted_cache = [&](const wchar_t *function_name) {
        TValue<String> name(
            test_context.vm().get_or_create_interned_string_value(
                function_name));
        Value function_value = load_global_from_module_for_test(
            test_context.thread(), code_obj, name);
        ASSERT_TRUE(has_native_layout<Function>(function_value));
        CodeObject *function_code =
            native_cast<Function>(function_value)->code_object.extract();
        ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
        const OperatorInlineCache &cache =
            function_code->inline_caches.operator_caches[0];
        EXPECT_FALSE(cache.trusted_handler.is_null());
        EXPECT_EQ(nullptr, cache.function);
        ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
        ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
    };

    expect_trusted_cache(L"add");
    expect_trusted_cache(L"sub");
    expect_trusted_cache(L"mul");
}

TEST(Interpreter, operator_eq_dispatch_reflected_python_cache_hit)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"eq"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Base:\n"
                                  L"    def __eq__(self, other):\n"
                                  L"        return 'base'\n"
                                  L"class Derived(Base):\n"
                                  L"    def __init__(self):\n"
                                  L"        self.marker = 6\n"
                                  L"    def __eq__(self, other):\n"
                                  L"        return self.marker\n"
                                  L"def eq(left, right):\n"
                                  L"    return left == right\n"
                                  L"left = Base()\n"
                                  L"right = Derived()\n"
                                  L"eq(left, right) * 10 + eq(left, right)\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(66), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.function);
    EXPECT_TRUE(cache.reflected_untrusted_call);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, operator_eq_dispatch_trusted_handler_cache)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"eq"));
    CodeObject *code_obj =
        test_context.compile_file(L"def eq(left, right):\n"
                                  L"    return left == right\n"
                                  L"eq('a', 'a')\n"
                                  L"eq('b', 'b')\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::True(), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    EXPECT_FALSE(cache.trusted_handler.is_null());
    EXPECT_EQ(nullptr, cache.function);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, operator_eq_dispatch_found_non_callable_raises_call_error)
{
    expect_python_error(L"class EqResult:\n"
                        L"    __eq__ = 123\n"
                        L"EqResult() == EqResult()\n",
                        L"TypeError", L"object is not callable");
}

TEST(Interpreter, operator_eq_dispatch_descriptor_lookup_exceptions)
{
    expect_python_error(L"class RaisesFromLookup:\n"
                        L"    class Descriptor:\n"
                        L"        def __get__(self, obj, cls):\n"
                        L"            raise ValueError\n"
                        L"    __eq__ = Descriptor()\n"
                        L"RaisesFromLookup() == RaisesFromLookup()\n",
                        L"ValueError", L"");
}

TEST(Interpreter, operator_eq_dispatch_call_exceptions_propagate)
{
    expect_python_error(L"class RaisesFromCall:\n"
                        L"    def __eq__(self, other):\n"
                        L"        raise ValueError\n"
                        L"RaisesFromCall() == RaisesFromCall()\n",
                        L"ValueError", L"");
}

TEST(Interpreter, operator_eq_dispatch_python_cache_installs_before_call)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"eq"));
    CodeObject *code_obj =
        test_context.compile_file(L"class EqResult:\n"
                                  L"    fail = True\n"
                                  L"    def __eq__(self, other):\n"
                                  L"        if EqResult.fail:\n"
                                  L"            raise ValueError\n"
                                  L"        return 9\n"
                                  L"def eq(left, right):\n"
                                  L"    return left == right\n"
                                  L"left = EqResult()\n"
                                  L"right = EqResult()\n"
                                  L"caught = 0\n"
                                  L"try:\n"
                                  L"    eq(left, right)\n"
                                  L"except ValueError:\n"
                                  L"    caught = 1\n"
                                  L"caught\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(1), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.function);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
}

TEST(Interpreter, sqrt_is_not_a_builtin)
{
    expect_python_error(L"sqrt(4)\n", L"NameError",
                        L"name 'sqrt' is not defined");
}

TEST(Interpreter, string_comparison_reports_unsupported_operands)
{
    expect_python_error(L"\"a\" < 1\n", L"TypeError",
                        L"unsupported operand type(s) for comparison");
}

TEST(Interpreter, subscript_load_passes_binary_slice_object)
{
    test::FileRunner file_runner(L"class Bag:\n"
                                 L"    def __getitem__(self, key):\n"
                                 L"        return key\n"
                                 L"Bag()[1:2]\n");
    Value actual = file_runner.return_value;

    ASSERT_TRUE(has_native_layout<Slice>(actual));
    Slice *slice = native_cast<Slice>(actual);
    EXPECT_EQ(Value::from_smi(1), slice->start);
    EXPECT_EQ(Value::from_smi(2), slice->stop);
    EXPECT_EQ(Value::None(), slice->step);
    EXPECT_EQ(file_runner.test_context().vm().slice_step_none_shape(),
              slice->get_shape());
}

TEST(Interpreter, subscript_load_passes_ternary_slice_object)
{
    test::FileRunner file_runner(L"class Bag:\n"
                                 L"    def __getitem__(self, key):\n"
                                 L"        return key\n"
                                 L"Bag()[1:2:3]\n");
    Value actual = file_runner.return_value;

    ASSERT_TRUE(has_native_layout<Slice>(actual));
    Slice *slice = native_cast<Slice>(actual);
    EXPECT_EQ(Value::from_smi(1), slice->start);
    EXPECT_EQ(Value::from_smi(2), slice->stop);
    EXPECT_EQ(Value::from_smi(3), slice->step);
    EXPECT_EQ(file_runner.test_context().vm().slice_general_shape(),
              slice->get_shape());
}

TEST(Interpreter, subscript_load_passes_none_for_omitted_slice_bounds)
{
    test::FileRunner file_runner(L"class Bag:\n"
                                 L"    def __getitem__(self, key):\n"
                                 L"        return key\n"
                                 L"Bag()[:]\n");
    Value actual = file_runner.return_value;

    ASSERT_TRUE(has_native_layout<Slice>(actual));
    Slice *slice = native_cast<Slice>(actual);
    EXPECT_EQ(Value::None(), slice->start);
    EXPECT_EQ(Value::None(), slice->stop);
    EXPECT_EQ(Value::None(), slice->step);
    EXPECT_EQ(file_runner.test_context().vm().slice_step_none_shape(),
              slice->get_shape());
}

TEST(HeavyInterpreter,
     slice_ordering_retains_fields_across_callback_reclamation)
{
    // CPython 3.14.5 slice_richcompare: identity shortcuts and tuple field
    // order.
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
owners = []
class Field:
    def __init__(self, marker):
        self.marker = marker
    def __eq__(self, other):
        owners.clear()
        garbage = []
        for i in range(30):
            garbage.append(Field(i))
        assert self.marker == 7
        assert other.marker == 8
        assert slice(slice(1)) < slice(slice(2))
        return False
    def __lt__(self, other):
        owners.clear()
        garbage = []
        for i in range(30):
            garbage.append(Field(i))
        assert self.marker == 7
        assert other.marker == 8
        assert slice((1,)) < slice((2,))
        return self
    def __le__(self, other):
        return self.__lt__(other)
    def __gt__(self, other):
        return self.__lt__(other)
    def __ge__(self, other):
        return self.__lt__(other)
def lt(a, b):
    return a < b
def le(a, b):
    return a <= b
def gt(a, b):
    return a > b
def ge(a, b):
    return a >= b
for compare in (lt, le, gt, ge):
    for step in (None, 1):
        for i in range(2):
            owners.append(slice(Field(7), None, step))
            owners.append(slice(Field(8), None, step))
            assert compare(owners[0], owners[1]).marker == 7
            assert owners == []
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, slice_constructor_uses_python_argument_convention)
{
    test::FileRunner unary_runner(L"slice(5)\n");
    Value unary = unary_runner.return_value;
    ASSERT_TRUE(has_native_layout<Slice>(unary));
    Slice *unary_slice = native_cast<Slice>(unary);
    EXPECT_EQ(Value::None(), unary_slice->start);
    EXPECT_EQ(Value::from_smi(5), unary_slice->stop);
    EXPECT_EQ(Value::None(), unary_slice->step);
    EXPECT_EQ(unary_runner.test_context().vm().slice_step_none_shape(),
              unary_slice->get_shape());

    test::FileRunner ternary_runner(L"slice(1, 2, 3)\n");
    Value ternary = ternary_runner.return_value;
    ASSERT_TRUE(has_native_layout<Slice>(ternary));
    Slice *ternary_slice = native_cast<Slice>(ternary);
    EXPECT_EQ(Value::from_smi(1), ternary_slice->start);
    EXPECT_EQ(Value::from_smi(2), ternary_slice->stop);
    EXPECT_EQ(Value::from_smi(3), ternary_slice->step);
    EXPECT_EQ(ternary_runner.test_context().vm().slice_general_shape(),
              ternary_slice->get_shape());
}

TEST(Interpreter, slice_constructor_rejects_keywords)
{
    expect_python_error(L"slice(stop=5)\n", L"TypeError",
                        L"invalid keyword argument");
}

TEST(Interpreter, slice_indices_rejects_invalid_consumed_values)
{
    expect_python_error(L"slice(None, None, 0).indices(5)\n", L"ValueError",
                        L"slice step cannot be zero");
    expect_python_error(
        L"slice('a', None).indices(5)\n", L"TypeError",
        L"slice indices must be integers or None or have an __index__ method");
    expect_python_error(
        L"slice(None, None, 'x').indices(5)\n", L"TypeError",
        L"slice indices must be integers or None or have an __index__ method");
    expect_python_error(L"slice(None).indices(-1)\n", L"ValueError",
                        L"length should not be negative");
    expect_python_error(
        L"slice(None).indices('x')\n", L"TypeError",
        L"slice indices must be integers or None or have an __index__ method");
}

TEST(Interpreter, normalize_slice_helpers_compute_selected_length)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<Slice> forward =
        make_slice(test_context.thread(), Value::from_smi(1),
                   Value::from_smi(8), Value::None());
    Expected<NormalizedNonstridedSlice> forward_result =
        normalize_nonstrided_slice_for_length(test_context.thread(), forward,
                                              10);
    ASSERT_TRUE(forward_result.has_value());
    NormalizedNonstridedSlice forward_normalized = forward_result.value();
    EXPECT_EQ(1, forward_normalized.start);
    EXPECT_EQ(7u, forward_normalized.selected_sequence_length);

    TValue<Slice> reverse = make_slice(test_context.thread(), Value::None(),
                                       Value::None(), Value::from_smi(-1));
    Expected<NormalizedGeneralSlice> reverse_result =
        normalize_general_slice_for_length(test_context.thread(), reverse, 5);
    ASSERT_TRUE(reverse_result.has_value());
    NormalizedGeneralSlice reverse_normalized = reverse_result.value();
    EXPECT_EQ(4, reverse_normalized.start);
    EXPECT_EQ(-1, reverse_normalized.stop);
    EXPECT_EQ(-1, reverse_normalized.step);
    EXPECT_EQ(5u, reverse_normalized.selected_sequence_length);
}

TEST(Interpreter, subscript_load_caches_inline_key_shape)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"get"));
    CodeObject *code_obj = test_context.compile_file(L"def get(xs, key):\n"
                                                     L"    return xs[key]\n"
                                                     L"xs = [11, 13, 17]\n"
                                                     L"first = get(xs, 1)\n"
                                                     L"second = get(xs, 2)\n"
                                                     L"first * 100 + second\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(1317), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    EXPECT_EQ(nullptr, cache.operand_lookup_validity_cells[1]);
    EXPECT_EQ(ShapeKey::from_value(Value::from_smi(1)),
              cache.operand_shape_keys[1]);
    EXPECT_EQ(test_context.vm().smi_shape(),
              test_context.vm().shape_for_key(cache.operand_shape_keys[1]));
    EXPECT_FALSE(cache.trusted_handler.is_null());
    EXPECT_EQ(nullptr, cache.function);
}

TEST(Interpreter, register_key_subscript_preserves_aliases_and_exceptions)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class Bag:
    def __getitem__(self, key):
        if key is self:
            return 17
        raise KeyError(key)

def read(obj, key):
    try:
        return obj[key]
    except KeyError:
        return key

def alias(obj):
    return obj[obj]

def checked(obj, present):
    if present:
        key = 0
    return obj[key]

bag = Bag()
assert alias(bag) == 17
assert alias(bag) == 17
assert read(bag, 3) == 3
assert read(bag, 4) == 4
assert read([5], 0) == 5
try:
    checked(bag, False)
    assert False
except UnboundLocalError:
    pass
checked([42], True)
)");
    EXPECT_EQ(Value::from_smi(42), result);
}

TEST(HeavyInterpreter, register_key_survives_getitem_descriptor_reentry)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class Descriptor:
    def __get__(self, obj, owner):
        def lookup(key):
            if key.fail:
                raise KeyError(key)
            return key
        return lookup

class Bag:
    __getitem__ = Descriptor()

class Key:
    pass

def read(bag, key):
    try:
        return bag[key]
    except KeyError:
        return None

bag = Bag()
key = Key()
key.fail = False
assert read(bag, key) is key
key.fail = True
assert read(bag, key) is None
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, subscript_load_caches_getitem_with_default_arguments)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"get"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Bag:\n"
                                  L"    def __getitem__(self, key, extra=5):\n"
                                  L"        return key + extra\n"
                                  L"def get(xs, key):\n"
                                  L"    return xs[key]\n"
                                  L"bag = Bag()\n"
                                  L"first = get(bag, 10)\n"
                                  L"second = get(bag, 20)\n"
                                  L"first * 100 + second\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(1525), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.function);
    EXPECT_EQ(2u, cache.n_args);
    EXPECT_TRUE(cache.has_self);
    EXPECT_EQ(FunctionCallAdaptation::Defaultable, cache.adaptation);
}

TEST(Interpreter, subscript_load_replaces_cache_for_different_key_shape)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"get"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Bag:\n"
                                  L"    def __getitem__(self, key):\n"
                                  L"        return 7\n"
                                  L"def get(obj, key):\n"
                                  L"    return obj[key]\n"
                                  L"bag = Bag()\n"
                                  L"first = get(bag, 1)\n"
                                  L"second = get(bag, None)\n"
                                  L"first * 10 + second\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(77), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    EXPECT_EQ(nullptr, cache.operand_lookup_validity_cells[1]);

    EXPECT_EQ(ShapeKey::from_value(Value::None()), cache.operand_shape_keys[1]);
    EXPECT_EQ(test_context.thread()->shape_of_value(Value::None()),
              test_context.vm().shape_for_key(cache.operand_shape_keys[1]));
    ASSERT_NE(nullptr, cache.function);
    EXPECT_EQ(2u, cache.n_args);
    EXPECT_TRUE(cache.has_self);
    EXPECT_EQ(FunctionCallAdaptation::FixedArity, cache.adaptation);
}

TEST(Interpreter, subscript_load_caches_slice_key_shape)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"get"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Bag:\n"
                                  L"    def __getitem__(self, key):\n"
                                  L"        return 7\n"
                                  L"def get(obj, stop):\n"
                                  L"    return obj[:stop]\n"
                                  L"bag = Bag()\n"
                                  L"first = get(bag, 1)\n"
                                  L"second = get(bag, 2)\n"
                                  L"first * 10 + second\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(77), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    EXPECT_EQ(ShapeKey::from_shape(test_context.vm().slice_step_none_shape()),
              cache.operand_shape_keys[1]);
    EXPECT_EQ(test_context.vm().slice_step_none_shape(),
              test_context.vm().shape_for_key(cache.operand_shape_keys[1]));
}

TEST(Interpreter, subscript_load_replaces_cache_for_different_slice_shapes)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"get"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Bag:\n"
                                  L"    def __getitem__(self, key):\n"
                                  L"        return 7\n"
                                  L"def get(obj, use_step):\n"
                                  L"    if use_step:\n"
                                  L"        return obj[1:2:3]\n"
                                  L"    return obj[1:2]\n"
                                  L"bag = Bag()\n"
                                  L"first = get(bag, False)\n"
                                  L"second = get(bag, True)\n"
                                  L"first * 10 + second\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(77), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(3u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &general_cache =
        function_code->inline_caches.operator_caches[1];
    const OperatorInlineCache &none_cache =
        function_code->inline_caches.operator_caches[2];
    EXPECT_EQ(ShapeKey::from_shape(test_context.vm().slice_general_shape()),
              general_cache.operand_shape_keys[1]);
    EXPECT_EQ(ShapeKey::from_shape(test_context.vm().slice_step_none_shape()),
              none_cache.operand_shape_keys[1]);
}

TEST(Interpreter, sequence_repeat_caches_trusted_integer_handlers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(L"n = 3\n"
                                            L"columns = [False] * n\n"
                                            L"flags = (False,) * n\n");
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
    const auto &caches = code->inline_caches.operator_caches;
    ASSERT_EQ(2u, caches.size());
    for(const OperatorInlineCache &cache: caches)
    {
        EXPECT_NE(nullptr, cache.trusted_handler.binary);
        EXPECT_EQ(ShapeKey::from_value(Value::from_smi(3)),
                  cache.operand_shape_keys[1]);
    }
    EXPECT_NE(caches[0].trusted_handler.binary,
              caches[1].trusted_handler.binary);
}

TEST(Interpreter, subscript_load_caches_trusted_builtin_slice_handlers)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    CodeObject *code_obj = test_context.compile_file(
        L"def list_nonstrided(xs):\n"
        L"    return xs[1:3]\n"
        L"def list_general(xs):\n"
        L"    return xs[::-1]\n"
        L"def tuple_nonstrided(xs):\n"
        L"    return xs[1:3]\n"
        L"def tuple_general(xs):\n"
        L"    return xs[::-1]\n"
        L"def str_nonstrided(xs):\n"
        L"    return xs[1:3]\n"
        L"def str_general(xs):\n"
        L"    return xs[::-1]\n"
        L"list_nonstrided_result = list_nonstrided([1, 2, 3, 4])\n"
        L"list_general_result = list_general([1, 2, 3, 4])\n"
        L"tuple_nonstrided_result = tuple_nonstrided((1, 2, 3, 4))\n"
        L"tuple_general_result = tuple_general((1, 2, 3, 4))\n"
        L"str_nonstrided_result = str_nonstrided('abcd')\n"
        L"str_general_result = str_general('abcd')\n"
        L"result = list_nonstrided_result[0] * 10000000\n"
        L"result += list_general_result[0] * 1000000\n"
        L"result += tuple_nonstrided_result[0] * 100000\n"
        L"result += tuple_general_result[0] * 10000\n"
        L"result += list_nonstrided_result[1] * 1000\n"
        L"result += list_general_result[3] * 100\n"
        L"result += tuple_nonstrided_result[1] * 10\n"
        L"result += tuple_general_result[3]\n"
        L"result\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_EQ(Value::from_smi(24243131), actual);

    TValue<String> str_nonstrided_result_name(
        test_context.vm().get_or_create_interned_string_value(
            L"str_nonstrided_result"));
    expect_string_value(
        load_global_from_module_for_test(test_context.thread(), code_obj,
                                         str_nonstrided_result_name),
        L"bc");
    TValue<String> str_general_result_name(
        test_context.vm().get_or_create_interned_string_value(
            L"str_general_result"));
    expect_string_value(
        load_global_from_module_for_test(test_context.thread(), code_obj,
                                         str_general_result_name),
        L"dcba");

    auto expect_trusted_slice_cache = [&](const wchar_t *function_name,
                                          Shape *expected_key_shape,
                                          BinaryHandler &handler_out) {
        TValue<String> function_name_value(
            test_context.vm().get_or_create_interned_string_value(
                function_name));
        Value function_value = load_global_from_module_for_test(
            test_context.thread(), code_obj, function_name_value);
        ASSERT_TRUE(has_native_layout<Function>(function_value));
        CodeObject *function_code =
            native_cast<Function>(function_value)->code_object.extract();
        const OperatorInlineCache *cache = nullptr;
        for(const OperatorInlineCache &candidate:
            function_code->inline_caches.operator_caches)
        {
            if(!candidate.trusted_handler.is_null() &&
               candidate.operand_shape_keys[1] ==
                   ShapeKey::from_shape(expected_key_shape))
            {
                cache = &candidate;
                break;
            }
        }
        ASSERT_NE(nullptr, cache);
        EXPECT_EQ(ShapeKey::from_shape(expected_key_shape),
                  cache->operand_shape_keys[1]);
        EXPECT_EQ(expected_key_shape, test_context.vm().shape_for_key(
                                          cache->operand_shape_keys[1]));
        EXPECT_NE(nullptr, cache->trusted_handler.binary);
        handler_out = cache->trusted_handler.binary;
    };

    BinaryHandler list_nonstrided_handler = nullptr;
    BinaryHandler tuple_nonstrided_handler = nullptr;
    BinaryHandler str_nonstrided_handler = nullptr;
    BinaryHandler list_general_handler = nullptr;
    BinaryHandler tuple_general_handler = nullptr;
    BinaryHandler str_general_handler = nullptr;

    expect_trusted_slice_cache(L"list_nonstrided",
                               test_context.vm().slice_step_none_shape(),
                               list_nonstrided_handler);
    expect_trusted_slice_cache(L"tuple_nonstrided",
                               test_context.vm().slice_step_none_shape(),
                               tuple_nonstrided_handler);
    expect_trusted_slice_cache(L"str_nonstrided",
                               test_context.vm().slice_step_none_shape(),
                               str_nonstrided_handler);
    expect_trusted_slice_cache(L"list_general",
                               test_context.vm().slice_general_shape(),
                               list_general_handler);
    expect_trusted_slice_cache(L"tuple_general",
                               test_context.vm().slice_general_shape(),
                               tuple_general_handler);
    expect_trusted_slice_cache(L"str_general",
                               test_context.vm().slice_general_shape(),
                               str_general_handler);

    EXPECT_NE(list_nonstrided_handler, list_general_handler);
    EXPECT_NE(tuple_nonstrided_handler, tuple_general_handler);
    EXPECT_NE(str_nonstrided_handler, str_general_handler);
}

TEST(Interpreter, subscript_store_caches_distinct_list_slice_handlers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(L"xs = [0, 1, 2]\n"
                                            L"xs[:2] = [3, 4]\n"
                                            L"xs[::2] = [5, 6]\n"
                                            L"xs\n");

    Value result = context.thread()->run_clovervm_code_object(code);
    ASSERT_TRUE(has_native_layout<List>(result));
    List *list = result.get_ptr<List>();
    ASSERT_EQ(3u, list->size());
    EXPECT_EQ(Value::from_smi(5), list->item_unchecked(0));
    EXPECT_EQ(Value::from_smi(4), list->item_unchecked(1));
    EXPECT_EQ(Value::from_smi(6), list->item_unchecked(2));

    const auto &caches = code->inline_caches.operator_caches;
    ASSERT_EQ(2u, caches.size());
    EXPECT_EQ(ShapeKey::from_shape(context.vm().slice_step_none_shape()),
              caches[0].operand_shape_keys[1]);
    EXPECT_EQ(ShapeKey::from_shape(context.vm().slice_general_shape()),
              caches[1].operand_shape_keys[1]);
    EXPECT_NE(nullptr, caches[0].trusted_handler.ternary);
    EXPECT_NE(nullptr, caches[1].trusted_handler.ternary);
    EXPECT_NE(caches[0].trusted_handler.ternary,
              caches[1].trusted_handler.ternary);
}

TEST(Interpreter, subscript_store_replaces_cache_for_different_key_shape)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"set_item"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Bag:\n"
                                  L"    def __init__(self):\n"
                                  L"        self.total = 0\n"
                                  L"    def __setitem__(self, key, value):\n"
                                  L"        self.total += value\n"
                                  L"def set_item(obj, key, value):\n"
                                  L"    obj[key] = value\n"
                                  L"bag = Bag()\n"
                                  L"set_item(bag, 1, 7)\n"
                                  L"set_item(bag, None, 11)\n"
                                  L"bag.total\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(18), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    EXPECT_EQ(nullptr, cache.operand_lookup_validity_cells[1]);
    EXPECT_EQ(ShapeKey::from_value(Value::None()), cache.operand_shape_keys[1]);
    ASSERT_NE(nullptr, cache.function);
    EXPECT_EQ(3u, cache.n_args);
    EXPECT_TRUE(cache.has_self);
    EXPECT_EQ(FunctionCallAdaptation::FixedArity, cache.adaptation);
}

TEST(Interpreter, subscript_store_cache_ignores_value_shape)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"set_item"));
    CodeObject *code_obj =
        test_context.compile_file(L"class Bag:\n"
                                  L"    def __init__(self):\n"
                                  L"        self.total = 0\n"
                                  L"    def __setitem__(self, key, value):\n"
                                  L"        if value is None:\n"
                                  L"            self.total += key\n"
                                  L"        else:\n"
                                  L"            self.total += value\n"
                                  L"def set_item(obj, key, value):\n"
                                  L"    obj[key] = value\n"
                                  L"bag = Bag()\n"
                                  L"set_item(bag, 1, 7)\n"
                                  L"set_item(bag, 2, None)\n"
                                  L"bag.total\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(9), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());
    const OperatorInlineCache &cache =
        function_code->inline_caches.operator_caches[0];
    ASSERT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
    EXPECT_EQ(ShapeKey::from_value(Value::from_smi(0)),
              cache.operand_shape_keys[1]);
    ASSERT_NE(nullptr, cache.function);
    EXPECT_EQ(3u, cache.n_args);
}

TEST(Interpreter, collection_literals_preserve_counts_across_byte_boundary)
{
    test::VmTestContext context;
    for(int count: {255, 256, 257})
    {
        SCOPED_TRACE(count);
        std::wstring items;
        std::wstring entries;
        for(int i = 0; i < count; ++i)
        {
            items += std::to_wstring(i) + L",";
            entries += std::to_wstring(i) + L":" +
                       std::to_wstring(count - 1 - i) + L",";
        }
        std::wstring source = L"n = " + std::to_wstring(count) + L"\na = [" +
                              items + L"]\nb = (" + items + L")\nd = {" +
                              entries + LR"(}
assert len(a) == n
assert len(b) == n
assert len(d) == n
assert list(d) == a
for i in range(n):
    assert a[i] == i
    assert b[i] == i
    assert d[i] == n - 1 - i
True
)";
        EXPECT_EQ(Value::True(), context.run_file(source.c_str()));
    }
}

TEST(Interpreter, dict_literal_returns_dict_object)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    Value actual = test_context.run_file(L"key = \"alpha\"\n"
                                         L"{key: 7, \"beta\": 9}\n");

    ASSERT_TRUE(actual.is_ptr());
    ASSERT_EQ(NativeLayoutId::Dict,
              actual.get_ptr<Object>()->native_layout_id());
    Dict *dict = actual.get_ptr<Dict>();
    EXPECT_EQ(2u, dict->size());

    Value alpha = test_context.vm()
                      .get_or_create_interned_string_value(L"alpha")
                      .raw_value();
    Value beta = test_context.vm()
                     .get_or_create_interned_string_value(L"beta")
                     .raw_value();
    EXPECT_EQ(
        Value::from_smi(7),
        dict->get_item_for_str(test_context.thread(),
                               TValue<String>::from_value_unchecked(alpha))
            .value());
    EXPECT_EQ(Value::from_smi(9),
              dict->get_item_for_str(test_context.thread(),
                                     TValue<String>::from_value_unchecked(beta))
                  .value());
}

TEST(Interpreter,
     dict_subscript_augmented_assignment_evaluates_receiver_and_key_once)
{
    g_next_counter = 0;

    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj =
        test_context.compile_file(L"xs = {\"alpha\": 10, \"beta\": 20}\n"
                                  L"def get_dict():\n"
                                  L"    return xs\n"
                                  L"def next_key():\n"
                                  L"    next_counter()\n"
                                  L"    return \"alpha\"\n"
                                  L"get_dict()[next_key()] += 7\n"
                                  L"xs[\"alpha\"]\n");

    TValue<String> name =
        test_context.vm().get_or_create_interned_string_value(L"next_counter");
    Value next_counter =
        make_intrinsic_function(&test_context.vm(), native_next_counter)
            .value()
            .raw_value();
    ASSERT_TRUE(store_module_global(test_context.thread(),
                                    code_obj->get_defining_module().extract(),
                                    name, next_counter));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(17), actual);
    EXPECT_EQ(1, g_next_counter);
}

TEST(Interpreter, subscript_store_rejects_tuple_item_assignment)
{
    expect_python_error(L"class Cls:\n"
                        L"    pass\n"
                        L"Cls.__mro__[0] = 1\n",
                        L"TypeError",
                        L"'tuple' object does not support item assignment");
}

TEST(Interpreter, subscript_store_tuple_item_assignment_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    class Cls:\n"
                        L"        pass\n"
                        L"    Cls.__mro__[0] = 1\n"
                        L"fail()\n",
                        L"TypeError",
                        L"'tuple' object does not support item assignment");
}

TEST(Interpreter, subscript_delete_rejects_tuple_item_deletion)
{
    expect_python_error(L"class Cls:\n"
                        L"    pass\n"
                        L"del Cls.__mro__[0]\n",
                        L"TypeError",
                        L"'tuple' object does not support item deletion");
}

TEST(Interpreter, subscript_delete_tuple_item_deletion_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    class Cls:\n"
                        L"        pass\n"
                        L"    del Cls.__mro__[0]\n"
                        L"fail()\n",
                        L"TypeError",
                        L"'tuple' object does not support item deletion");
}

TEST(Interpreter,
     subscript_augmented_assignment_evaluates_receiver_and_index_once)
{
    g_next_counter = 0;

    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj =
        test_context.compile_file(L"xs = [10, 20, 30]\n"
                                  L"def get_list():\n"
                                  L"    return xs\n"
                                  L"get_list()[next_counter()] += 7\n"
                                  L"xs[0]\n");

    TValue<String> name =
        test_context.vm().get_or_create_interned_string_value(L"next_counter");
    Value next_counter =
        make_intrinsic_function(&test_context.vm(), native_next_counter)
            .value()
            .raw_value();
    ASSERT_TRUE(store_module_global(test_context.thread(),
                                    code_obj->get_defining_module().extract(),
                                    name, next_counter));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(17), actual);
    EXPECT_EQ(1, g_next_counter);
}

TEST(Interpreter, subscript_load_rejects_non_integer_list_index)
{
    expect_python_error(L"xs = [1, 2, 3]\n"
                        L"xs['x']\n",
                        L"TypeError",
                        L"list indices must be integers or slices");
}

TEST(Interpreter, subscript_load_non_integer_list_index_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    xs = [1, 2, 3]\n"
                        L"    return xs['x']\n"
                        L"fail()\n",
                        L"TypeError",
                        L"list indices must be integers or slices");
}

TEST(Interpreter, subscript_load_rejects_non_integer_tuple_index)
{
    expect_python_error(L"class Cls:\n"
                        L"    pass\n"
                        L"Cls.__mro__['x']\n",
                        L"TypeError",
                        L"tuple indices must be integers or slices");
}

TEST(Interpreter, subscript_load_slice_reports_invalid_consumed_values)
{
    expect_python_error(L"[1, 2, 3][slice(None, None, 0)]\n", L"ValueError",
                        L"slice step cannot be zero");
    expect_python_error(
        L"(1, 2, 3)[slice('a', None)]\n", L"TypeError",
        L"slice indices must be integers or None or have an __index__ method");
    expect_python_error(
        L"'abc'[slice(None, None, 'x')]\n", L"TypeError",
        L"slice indices must be integers or None or have an __index__ method");
}

TEST(Interpreter, subscript_load_rejects_non_integer_string_index)
{
    expect_python_error(L"'abc'['x']\n", L"TypeError",
                        L"string indices must be integers or slices");
}

TEST(Interpreter, subscript_load_rejects_oversized_bigint_index)
{
    expect_python_error(L"[1, 2][int('288230376151711744')]\n",
                        L"OverflowError", L"integer overflow");
    expect_python_error(L"(1, 2)[int('288230376151711744')]\n",
                        L"OverflowError", L"integer overflow");
    expect_python_error(L"'ab'[int('288230376151711744')]\n", L"OverflowError",
                        L"integer overflow");
    expect_python_error(L"[1, 2][slice(int('288230376151711744'), None)]\n",
                        L"OverflowError", L"integer overflow");
}

TEST(Interpreter, subscript_load_rejects_out_of_range_list_index)
{
    expect_python_error(L"xs = [1, 2, 3]\n"
                        L"xs[3]\n",
                        L"IndexError", L"list index out of range");
}

TEST(Interpreter, subscript_load_out_of_range_list_index_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    xs = [1, 2, 3]\n"
                        L"    return xs[3]\n"
                        L"fail()\n",
                        L"IndexError", L"list index out of range");
}

TEST(Interpreter, subscript_load_rejects_out_of_range_tuple_index)
{
    expect_python_error(L"class Cls:\n"
                        L"    pass\n"
                        L"Cls.__mro__[2]\n",
                        L"IndexError", L"tuple index out of range");
}

TEST(Interpreter, subscript_load_out_of_range_tuple_index_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    class Cls:\n"
                        L"        pass\n"
                        L"    return Cls.__mro__[2]\n"
                        L"fail()\n",
                        L"IndexError", L"tuple index out of range");
}

TEST(Interpreter, subscript_load_missing_dict_key_raises_key_error)
{
    expect_python_error(L"xs = {\"alpha\": 1}\n"
                        L"xs[\"beta\"]\n",
                        L"KeyError", L"beta");
}

TEST(Interpreter, subscript_load_missing_dict_key_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    xs = {\"alpha\": 1}\n"
                        L"    return xs[\"beta\"]\n"
                        L"fail()\n",
                        L"KeyError", L"beta");
}

TEST(Interpreter, subscript_load_rejects_non_subscriptable_receiver)
{
    expect_python_error(L"1[0]\n", L"TypeError",
                        L"object is not subscriptable");
}

TEST(Interpreter, subscript_load_non_subscriptable_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    return 1[0]\n"
                        L"fail()\n",
                        L"TypeError", L"object is not subscriptable");
}

TEST(Interpreter, subscript_delete_rejects_non_subscriptable_receiver)
{
    expect_python_error(L"del (1)[0]\n", L"TypeError",
                        L"object is not subscriptable");
}

TEST(Interpreter, subscript_delete_missing_dict_key_raises_key_error)
{
    expect_python_error(L"xs = {\"alpha\": 1}\n"
                        L"del xs[\"beta\"]\n",
                        L"KeyError", L"beta");
}

TEST(Interpreter, subscript_delete_missing_dict_key_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    xs = {\"alpha\": 1}\n"
                        L"    del xs[\"beta\"]\n"
                        L"fail()\n",
                        L"KeyError", L"beta");
}

TEST(Interpreter, attribute_load_and_store_syntax)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> obj_name(
        test_context.vm().get_or_create_interned_string_value(L"obj"));
    TValue<String> attr_name(
        test_context.vm().get_or_create_interned_string_value(L"value"));

    CodeObject *code_obj = test_context.compile_file(L"class Cls:\n"
                                                     L"    pass\n"
                                                     L"obj = Cls()\n"
                                                     L"obj.value = 7\n"
                                                     L"obj.value\n");
    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(7), actual);
    Value obj_value = load_global_from_module_for_test(test_context.thread(),
                                                       code_obj, obj_name);
    ASSERT_TRUE(obj_value.is_ptr());
    ASSERT_EQ(NativeLayoutId::Instance,
              obj_value.get_ptr<Object>()->native_layout_id());
    EXPECT_EQ(Value::from_smi(7),
              obj_value.get_ptr<Instance>()->get_own_property(attr_name));
}

TEST(Interpreter, store_attr_caches_instance_add_transition)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> function_name(
        test_context.vm().get_or_create_interned_string_value(L"make"));
    CodeObject *code_obj = test_context.compile_file(L"class Cls:\n"
                                                     L"    pass\n"
                                                     L"def make(value):\n"
                                                     L"    obj = Cls()\n"
                                                     L"    obj.value = value\n"
                                                     L"    return obj.value\n"
                                                     L"make(1)\n"
                                                     L"make(2)\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(2), actual);

    Value function_value = load_global_from_module_for_test(
        test_context.thread(), code_obj, function_name);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    CodeObject *function_code =
        native_cast<Function>(function_value)->code_object.extract();
    ASSERT_EQ(1u,
              function_code->inline_caches.attribute_mutation_caches.size());
    const AttributeMutationInlineCache &cache =
        function_code->inline_caches.attribute_mutation_caches[0];
    ASSERT_NE(nullptr, cache.receiver_shape);
    ASSERT_NE(nullptr, cache.plan.next_shape);
    ASSERT_TRUE(cache.plan.storage_location().is_found());
    EXPECT_TRUE(cache.plan.is_add_own_property());
    ASSERT_NE(nullptr, cache.lookup_validity_cell);
    EXPECT_TRUE(cache.lookup_validity_cell->is_valid());
}

TEST(Interpreter, del_attr_deletes_instance_property_and_caches_plan)
{
    test::VmTestContext test_context;
    ThreadState *thread = test_context.thread();
    ThreadState::ActivationScope activation_scope(thread);

    Value function_value = make_test_function(test_context, L"clear",
                                              L"def clear(obj):\n"
                                              L"    del obj.value\n");
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    StackRoot<TValue<Function>> clear(
        thread, TValue<Function>::from_value_assumed(function_value));
    StackHeapRoot<CodeObject> call_code(
        thread, test_context.compile_file(L"clear(obj)\n42\n"));
    CodeObject *function_code = clear.extract()->code_object.extract();
    ASSERT_EQ(uint8_t(Bytecode::DelAttr),
              function_code->code[bytecode_length(Bytecode::Enter)]);
    ASSERT_TRUE(function_code->inline_caches.attribute_read_caches.empty());
    ASSERT_EQ(1u,
              function_code->inline_caches.attribute_mutation_caches.size());

    StackHeapRoot<ClassObject> cls(thread,
                                   thread->make_internal_raw<ClassObject>(
                                       thread, interned_string(thread, L"Cls"),
                                       2, test_context.vm().object_class(),
                                       NativeLayoutId::Instance));
    StackHeapRoot<Instance> first(
        thread, thread->make_internal_raw<Instance>(cls.get()));
    ASSERT_TRUE(first
                    ->set_own_property(test_context.thread(),
                                       interned_string(thread, L"value"),
                                       Value::from_smi(7))
                    .value());

    store_global_to_module_for_test(test_context, call_code.get(), L"clear",
                                    clear.value());
    store_global_to_module_for_test(test_context, call_code.get(), L"obj",
                                    Value::from_oop(first.get()));
    EXPECT_EQ(Value::from_smi(42),
              thread->run_clovervm_code_object(call_code.get()));
    EXPECT_TRUE(first->get_own_property(interned_string(thread, L"value"))
                    .is_not_present());

    function_code = clear.extract()->code_object.extract();
    ASSERT_EQ(1u,
              function_code->inline_caches.attribute_mutation_caches.size());
    const AttributeMutationInlineCache &cache =
        function_code->inline_caches.attribute_mutation_caches[0];
    ASSERT_NE(nullptr, cache.receiver_shape);
    EXPECT_TRUE(cache.plan.is_delete_own_property());
    ASSERT_NE(nullptr, cache.plan.next_shape);
    EXPECT_TRUE(cache.plan.storage_location().is_found());
    ASSERT_NE(nullptr, cache.lookup_validity_cell);
    EXPECT_TRUE(cache.lookup_validity_cell->is_valid());

    StackHeapRoot<Instance> second(
        thread, thread->make_internal_raw<Instance>(cls.get()));
    ASSERT_TRUE(second
                    ->set_own_property(test_context.thread(),
                                       interned_string(thread, L"value"),
                                       Value::from_smi(8))
                    .value());
    store_global_to_module_for_test(test_context, call_code.get(), L"obj",
                                    Value::from_oop(second.get()));
    EXPECT_EQ(Value::from_smi(42),
              thread->run_clovervm_code_object(call_code.get()));
    EXPECT_TRUE(second->get_own_property(interned_string(thread, L"value"))
                    .is_not_present());
}

TEST(Interpreter, del_attr_missing_attribute_raises_attribute_error)
{
    test::VmTestContext test_context;
    ThreadState *thread = test_context.thread();
    ThreadState::ActivationScope activation_scope(thread);

    Value function_value = make_test_function(test_context, L"clear",
                                              L"def clear(obj):\n"
                                              L"    del obj.value\n");
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    StackRoot<TValue<Function>> clear(
        thread, TValue<Function>::from_value_assumed(function_value));
    StackHeapRoot<CodeObject> call_code(
        thread, test_context.compile_file(L"clear(obj)\n"));
    ClassObject *cls = thread->make_internal_raw<ClassObject>(
        thread, interned_string(thread, L"Cls"), 2,
        test_context.vm().object_class(), NativeLayoutId::Instance);
    Instance *obj = thread->make_internal_raw<Instance>(cls);
    store_global_to_module_for_test(test_context, call_code.get(), L"clear",
                                    clear.value());
    store_global_to_module_for_test(test_context, call_code.get(), L"obj",
                                    Value::from_oop(obj));

    Value actual = thread->run_clovervm_code_object(call_code.get());
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(thread, L"AttributeError", L"");
}

TEST(Interpreter, cached_class_read_reclassifies_replaced_class_attribute)
{
    test::FileRunner run(LR"(
class Base:
    value = 7

class Child(Base):
    pass

class Descriptor:
    def __get__(self, obj, owner):
        assert obj is None
        assert owner is Child
        return 42

def read():
    return Child.value

assert read() == 7
Base.value = Descriptor()
assert read() == 42
Base.value = 8
read()
)");
    EXPECT_EQ(Value::from_smi(8), run.return_value);
}

TEST(Interpreter, cached_instance_read_reclassifies_replaced_class_attribute)
{
    test::FileRunner run(LR"(
class Descriptor:
    def __get__(self, obj, owner):
        return 42

class Base:
    value = 7

class Child(Base):
    pass

def read(obj):
    return obj.value

obj = Child()
assert read(obj) == 7
Base.value = Descriptor()
read(obj)
)");
    EXPECT_EQ(Value::from_smi(42), run.return_value);
}

TEST(Interpreter,
     instance_read_reclassifies_class_value_after_type_gains_getter)
{
    test::FileRunner run(LR"(
class Candidate:
    pass

candidate = Candidate()

class C:
    value = candidate

def read(obj):
    return obj.value

obj = C()
assert read(obj) is candidate

def getter(self, obj, owner):
    return 42

Candidate.__get__ = getter
read(obj)
)");
    EXPECT_EQ(Value::from_smi(42), run.return_value);
}

TEST(Interpreter, instance_descriptor_getter_uses_lookup_binding_and_precedence)
{
    test::FileRunner run(LR"(
class Base:
    pass

class Child(Base):
    pass

class Data:
    def __get__(self, obj, owner, default=3):
        if obj is None:
            return owner
        assert owner is Child
        return obj.marker + default

    def __set__(self, obj, value):
        assert False

class NonData:
    def __get__(self, obj, owner):
        assert False

obj = Child()
obj.x = 7
obj.y = 11
obj.marker = 39
Base.x = Data()
Base.y = NonData()
assert obj.x == 42
assert obj.y == 11
assert Child.x is Child
assert Base.x is Base
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, cached_instance_descriptor_getter_uses_current_receiver)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> code{context.thread(), context.compile_file(LR"(
class Hooks:
    def __get__(self, obj, owner, delta=3):
        assert self is descriptor
        assert owner is Child
        return obj.marker + delta

class Descriptor(Hooks):
    pass

class Bad:
    def __get__(self, obj, owner, *, required):
        return required

class Fallback:
    x = 61

class Base(Fallback):
    pass

class Child(Base):
    pass

descriptor = Descriptor()
bad = Bad()
Base.x = descriptor
first = Child()
second = Child()
first.marker = 20
second.marker = 39

def read(obj):
    return obj.x

def read_bad(obj):
    try:
        return obj.x
    except TypeError as error:
        return str(error) == "wrong number of arguments"
)")};
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(code.get())
                     .is_exception_marker());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), code.get(),
            interned_string(context.thread(), name));
    };
    StackRoot<TValue<Function>> reader{
        context.thread(),
        TValue<Function>::from_value_assumed(global(L"read"))};
    StackRoot<Value> first{context.thread(), global(L"first")};
    StackRoot<Value> second{context.thread(), global(L"second")};
    auto &cache = reader.value()
                      .extract()
                      ->code_object.extract()
                      ->inline_caches.attribute_read_caches.at(0);
    auto read = [&](Value receiver) {
        return context.thread()->call_clovervm_function(reader.value(),
                                                        receiver);
    };

    auto *descriptor_type = native_cast<ClassObject>(global(L"Descriptor"));
    descriptor_type->freeze(context.thread());
    EXPECT_EQ(Value::from_smi(23), read(first.value()));
    EXPECT_EQ(nullptr,
              cache.lookup_validity_cell);  // __class__ can still change.

    auto freeze_object = [](ThreadState *thread, Object *object) {
        Shape *shape = object->get_shape();
        object->set_shape(
            thread,
            shape->clone_with_flags(shape->flags() | immutable_shape_flags()));
    };
    freeze_object(context.thread(), global(L"descriptor").get_ptr<Object>());
    EXPECT_EQ(Value::from_smi(23), read(first.value()));
    EXPECT_EQ(nullptr, cache.lookup_validity_cell);  // Hooks is still mutable.

    native_cast<ClassObject>(global(L"Hooks"))->freeze(context.thread());
    EXPECT_EQ(Value::from_smi(23), read(first.value()));
    ASSERT_TRUE(cache.matches(second.value()));
    ASSERT_EQ(AttributeReadPlanKind::NonDataDescriptorGet, cache.plan.kind);
    EXPECT_EQ(FunctionCallAdaptation::Defaultable, cache.plan.adaptation);
    StackHeapRoot<ValidityCell> cell(context.thread(),
                                     cache.lookup_validity_cell);
    EXPECT_EQ(Value::from_smi(42), read(second.value()));
    EXPECT_EQ(cell.get(), cache.lookup_validity_cell);

    auto name = interned_string(context.thread(), L"x");
    auto *first_object = first.value().get_ptr<Object>();
    ASSERT_TRUE(
        first_object
            ->set_own_property(context.thread(), name, Value::from_smi(9))
            .value());
    EXPECT_EQ(Value::from_smi(9), read(first.value()));
    EXPECT_EQ(Value::from_smi(42), read(second.value()));

    StackHeapRoot<ClassObject> base(context.thread(),
                                    native_cast<ClassObject>(global(L"Base")));
    ASSERT_TRUE(
        base->set_own_property(context.thread(), name, Value::from_smi(57))
            .value());
    EXPECT_FALSE(cache.matches(second.value()));
    EXPECT_EQ(Value::from_smi(57), read(second.value()));
    ASSERT_TRUE(base->delete_own_property(context.thread(), name));
    EXPECT_FALSE(cache.matches(second.value()));
    EXPECT_EQ(Value::from_smi(61), read(second.value()));

    native_cast<ClassObject>(global(L"Bad"))->freeze(context.thread());
    StackRoot<Value> bad{context.thread(), global(L"bad")};
    freeze_object(context.thread(), bad.value().get_ptr<Object>());
    ASSERT_TRUE(
        base->set_own_property(context.thread(), name, bad.value()).value());
    StackRoot<TValue<Function>> bad_reader{
        context.thread(),
        TValue<Function>::from_value_assumed(global(L"read_bad"))};
    EXPECT_EQ(Value::True(), context.thread()->call_clovervm_function(
                                 bad_reader.value(), second.value()));
    EXPECT_EQ(nullptr, bad_reader.value()
                           .extract()
                           ->code_object.extract()
                           ->inline_caches.attribute_read_caches.at(0)
                           .lookup_validity_cell);
}

TEST(Interpreter, builtin_property_reads_and_accessor_copies)
{
    test::FileRunner run(LR"(
class Base:
    def get_value(self):
        "original getter"
        return self.stored

    def set_value(self, incoming):
        self.stored = incoming
        return 123

    def delete_value(self):
        del self.stored
        return 456

    value = property(get_value)
    value = value.setter(set_value)
    value = value.deleter(delete_value)

class Child(Base):
    pass

p = Base.value
assert Child.value is p
assert p.__get__(None, Base) is p
assert p.__doc__ == "original getter"
assert p.fget is not None and p.fset is not None and p.fdel is not None

obj = Child()
assert p.__set__(obj, 41) is None
assert obj.value == 41
assert p.__delete__(obj) is None
try:
    obj.stored
except AttributeError:
    pass
else:
    assert False

def replacement(obj):
    "replacement getter"
    return 42

copy = p.getter(replacement)
assert copy is not p
assert copy.fget is replacement and copy.fset is p.fset and copy.fdel is p.fdel
assert copy.__doc__ == "replacement getter"
assert p.getter(None).fget is p.fget
assert p.__doc__ == "original getter"

explicit = property(fget=p.fget, doc="explicit")
assert explicit.getter(replacement).__doc__ == "explicit"
try:
    p.fget = replacement
except AttributeError:
    pass
else:
    assert False

class DerivedProperty(property):
    pass

derived = DerivedProperty(replacement)
assert derived.getter(p.fget).__class__ is DerivedProperty
assert derived.__get__(obj) == 42
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, builtin_property_observes_reinitialization_after_cache_hit)
{
    test::FileRunner run(LR"(
class C:
    pass

first = C()
second = C()
first.x = 100
second.x = 200

def get(obj):
    return 1 if obj is first else 2

class Accessor:
    def __call__(self, obj):
        return 3 if obj is first else 4

p = property(get)
C.x = p

def read(obj):
    return obj.x

assert read(first) == 1
assert read(second) == 2
p.__init__(fget=Accessor())
assert read(first) == 3
assert read(second) == 4
assert C.x is p

p.__init__()
try:
    read(first)
except AttributeError:
    pass
else:
    assert False

for name in ("set", "delete"):
    try:
        if name == "set":
            p.__set__(first, 0)
        else:
            p.__delete__(first)
    except AttributeError:
        pass
    else:
        assert False
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, exact_property_load_attr_plan_preserves_lookup)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class C:
    pass

class P(property):
    def __get__(self, obj, owner):
        return 55

def get(obj, delta=3):
    return obj.marker + delta

def read(obj):
    return obj.x

first = C()
second = C()
first.x = 70
second.x = 80
first.marker = 39
second.marker = 40

p = property(get)
C.x = p
assert read(first) == 42
assert read(second) == 43
C.x = P(get)
assert read(first) == 55
C.x = p
assert read(first) == 42
assert read(second) == 43
assert C.x is p
assert getattr(second, "x") == 43

class AccessorHook:
    def __get__(self, obj, owner):
        def bound(receiver):
            return receiver.marker + 5
        return bound

class Accessor:
    __call__ = AccessorHook()

# The existing exact-property plan stays valid across this in-place update.
p.__init__(Accessor())
assert read(first) == 44
assert read(second) == 45
assert getattr(first, "x") == 44
)");
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());

    Value receiver = load_global_from_module_for_test(
        context.thread(), code, interned_string(context.thread(), L"second"));
    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), receiver, interned_string(context.thread(), L"x"));
    EXPECT_EQ(AttributeReadPlanKind::ExactPropertyGet, descriptor.plan.kind);
    Value cls = load_global_from_module_for_test(
        context.thread(), code, interned_string(context.thread(), L"C"));
    EXPECT_EQ(
        AttributeReadPlanKind::DataDescriptorGet,
        resolve_attr_read_descriptor(context.thread(), cls,
                                     interned_string(context.thread(), L"x"))
            .plan.kind);

    Value read = load_global_from_module_for_test(
        context.thread(), code, interned_string(context.thread(), L"read"));
    ASSERT_TRUE(has_native_layout<Function>(read));
    const AttributeReadInlineCache &cache =
        native_cast<Function>(read)
            ->code_object.extract()
            ->inline_caches.attribute_read_caches.at(0);
    EXPECT_TRUE(cache.matches(receiver));
    EXPECT_EQ(AttributeReadPlanKind::ExactPropertyGet, cache.plan.kind);
}

TEST(Interpreter, property_subclass_reinitialization_restores_deleted_doc)
{
    test::FileRunner run(LR"(
class P(property):
    pass

p = P(doc="original")
del p.__doc__
p.__init__(doc="reinitialized")
assert p.__doc__ == "reinitialized"
p.__doc__ = "assigned"
assert p.__doc__ == "assigned"

class Getter:
    def get_doc(self):
        del p.__doc__
        return "inferred"

    __doc__ = property(get_doc)

    def __call__(self, obj):
        return 42

p.__init__(Getter())
assert p.__doc__ == "inferred"
p.__doc__ = "assigned after inference"
assert p.__doc__ == "assigned after inference"
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, property_subclass_copy_accepts_deleted_doc)
{
    test::FileRunner run(LR"(
class P(property):
    pass

p = P(doc="original")
del p.__doc__
copy = p.getter(None)
assert copy is not p
assert copy.__class__ is P
assert copy.__doc__ is None
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, cached_descriptor_setter_uses_current_receiver_and_value)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> code{context.thread(), context.compile_file(LR"(
class Hooks:
    def __set__(self, obj, value, bias=1):
        obj.stored = value + self.delta + bias

class Descriptor(Hooks):
    pass

class Base:
    pass

class Child(Base):
    pass

descriptor = Descriptor()
descriptor.delta = 3
replacement = Descriptor()
replacement.delta = 10
Base.x = descriptor
first = Child()
second = Child()
first.stored = 0
second.stored = 0

def store(obj, value):
    obj.x = value
)")};
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(code.get())
                     .is_exception_marker());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), code.get(),
            interned_string(context.thread(), name));
    };
    StackRoot<TValue<Function>> writer{
        context.thread(),
        TValue<Function>::from_value_assumed(global(L"store"))};
    StackRoot<Value> first{context.thread(), global(L"first")};
    StackRoot<Value> second{context.thread(), global(L"second")};
    auto &cache = writer.value()
                      .extract()
                      ->code_object.extract()
                      ->inline_caches.attribute_mutation_caches.at(0);
    auto store = [&](Value receiver, int64_t rhs) {
        return context.thread()->call_clovervm_function(
            writer.value(), receiver, Value::from_smi(rhs));
    };

    native_cast<ClassObject>(global(L"Descriptor"))->freeze(context.thread());
    EXPECT_EQ(Value::None(), store(first.value(), 1));
    EXPECT_EQ(nullptr, cache.lookup_validity_cell);

    for(const wchar_t *name: {L"descriptor", L"replacement"})
    {
        Object *object = global(name).get_ptr<Object>();
        Shape *shape = object->get_shape();
        object->set_shape(
            context.thread(),
            shape->clone_with_flags(shape->flags() | immutable_shape_flags()));
    }
    EXPECT_EQ(Value::None(), store(first.value(), 2));
    EXPECT_EQ(nullptr, cache.lookup_validity_cell);  // Hooks is still mutable.

    native_cast<ClassObject>(global(L"Hooks"))->freeze(context.thread());
    EXPECT_EQ(Value::None(), store(first.value(), 38));
    ASSERT_TRUE(cache.matches(second.value()));
    ASSERT_TRUE(cache.plan.is_descriptor_set());
    EXPECT_EQ(global(L"descriptor"), cache.plan.descriptor);
    EXPECT_EQ(Value::None(), store(second.value(), 39));
    auto stored = interned_string(context.thread(), L"stored");
    EXPECT_EQ(Value::from_smi(42),
              first.value().get_ptr<Object>()->get_own_property(stored));
    EXPECT_EQ(Value::from_smi(43),
              second.value().get_ptr<Object>()->get_own_property(stored));

    StackHeapRoot<ClassObject> base(context.thread(),
                                    native_cast<ClassObject>(global(L"Base")));
    auto name = interned_string(context.thread(), L"x");
    ASSERT_TRUE(
        base->set_own_property(context.thread(), name, global(L"replacement"))
            .value());
    EXPECT_FALSE(cache.matches(second.value()));
    EXPECT_EQ(Value::None(), store(second.value(), 40));
    ASSERT_TRUE(cache.matches(second.value()));
    EXPECT_EQ(global(L"replacement"), cache.plan.descriptor);
    EXPECT_EQ(Value::from_smi(51),
              second.value().get_ptr<Object>()->get_own_property(stored));

    ASSERT_TRUE(base->delete_own_property(context.thread(), name));
    EXPECT_FALSE(cache.matches(second.value()));
    EXPECT_EQ(Value::None(), store(second.value(), 42));
    EXPECT_EQ(Value::from_smi(42),
              second.value().get_ptr<Object>()->get_own_property(name));
}

TEST(Interpreter, store_attr_invokes_property_setter_and_ignores_result)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class C:
    def get(self):
        return self.stored

    def set(self, value, delta=1):
        self.stored = value + delta
        return -1

obj = C()

def store(obj, value):
    obj.x = value

store(obj, 10)
store(obj, 20)
p = property(C.get, C.set)
C.x = p
store(obj, 41)
assert obj.x == 42
assert obj.stored == 42
store(obj, 41)

def replacement(obj, value):
    obj.stored = value * 2

p.__init__(C.get, replacement)
store(obj, 25)
assert obj.x == 50

def raising_setter(obj, value):
    raise ValueError(value)

p.__init__(C.get, raising_setter)
try:
    store(obj, 99)
except ValueError as error:
    assert error.args == (99,)
else:
    assert False
assert obj.x == 50

class CallableSetter:
    def __call__(self, obj, value):
        obj.stored = value + 1

p.__init__(C.get, CallableSetter())
store(obj, 50)
assert obj.x == 51

C.x = property(C.get)
try:
    store(obj, 1)
except AttributeError:
    pass
else:
    assert False

class DeleteOnly:
    def __delete__(self, obj):
        assert False

C.x = DeleteOnly()
try:
    store(obj, 1)
except AttributeError:
    pass
else:
    assert False
assert obj.x == 20

class BadSetter:
    __set__ = None

C.x = BadSetter()
try:
    store(obj, 1)
except TypeError:
    pass
else:
    assert False

C.x = p
p.__init__(C.get, replacement)
store(obj, 30)
assert obj.x == 60
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
    Value writer = load_global_from_module_for_test(
        context.thread(), code, interned_string(context.thread(), L"store"));
    ASSERT_TRUE(has_native_layout<Function>(writer));
    const auto &cache = native_cast<Function>(writer)
                            ->code_object.extract()
                            ->inline_caches.attribute_mutation_caches.at(0);
    EXPECT_EQ(AttributeMutationPlanKind::ExactPropertySet, cache.plan.kind);
}

TEST(Interpreter, store_attr_add_slot_does_not_cache_mutable_descriptor_type)
{
    test::FileRunner run(LR"(
class Candidate:
    pass

candidate = Candidate()
class C:
    x = candidate

def store(obj, value):
    obj.x = value

first = C()
second = C()
store(first, 10)
store(first, 20)

def setter(self, receiver, value):
    assert self is candidate
    receiver.seen = value

Candidate.__set__ = setter
store(second, 41)
assert second.seen == 41
assert second.x is candidate
store(first, 42)
assert first.seen == 42
assert first.x == 20
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, store_attr_setter_reenters_and_propagates_exceptions)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class Replacement:
    def __set__(self, obj, value):
        obj.stored = value

class Original:
    def __set__(self, obj, value):
        C.x = Replacement()
        store(obj, value)
        raise ValueError("setter exception")

class C:
    x = Original()

def store(obj, value):
    obj.x = value

obj = C()
try:
    store(obj, [42])
except ValueError as error:
    assert str(error) == "setter exception"
else:
    assert False
assert obj.stored[0] == 42
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, cached_descriptor_deleter_uses_current_receiver)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> code{context.thread(), context.compile_file(LR"(
class Hooks:
    def __delete__(self, obj, bias=1):
        obj.stored = self.marker + bias
        return -1

class Descriptor(Hooks):
    pass

class Base:
    pass

class Child(Base):
    pass

first = Child()
second = Child()
first.x = 10
second.x = 20
first.stored = 0
second.stored = 0
descriptor = Descriptor()
descriptor.marker = 41
replacement = Descriptor()
replacement.marker = 50
Base.x = descriptor

def erase(obj):
    del obj.x
)")};
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(code.get())
                     .is_exception_marker());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), code.get(),
            interned_string(context.thread(), name));
    };
    StackRoot<TValue<Function>> eraser{
        context.thread(),
        TValue<Function>::from_value_assumed(global(L"erase"))};
    StackRoot<Value> first{context.thread(), global(L"first")};
    StackRoot<Value> second{context.thread(), global(L"second")};
    auto &cache = eraser.value()
                      .extract()
                      ->code_object.extract()
                      ->inline_caches.attribute_mutation_caches.at(0);
    auto erase = [&](Value receiver) {
        return context.thread()->call_clovervm_function(eraser.value(),
                                                        receiver);
    };
    auto stored = interned_string(context.thread(), L"stored");

    native_cast<ClassObject>(global(L"Descriptor"))->freeze(context.thread());
    native_cast<ClassObject>(global(L"Hooks"))->freeze(context.thread());
    EXPECT_EQ(Value::None(), erase(first.value()));
    EXPECT_EQ(nullptr, cache.lookup_validity_cell);

    for(const wchar_t *name: {L"descriptor", L"replacement"})
    {
        Object *object = global(name).get_ptr<Object>();
        Shape *shape = object->get_shape();
        object->set_shape(
            context.thread(),
            shape->clone_with_flags(shape->flags() | immutable_shape_flags()));
    }
    ASSERT_TRUE(
        first.value()
            .get_ptr<Object>()
            ->set_own_property(context.thread(), stored, Value::from_smi(0))
            .value());
    EXPECT_EQ(Value::None(), erase(first.value()));
    ASSERT_TRUE(cache.matches(second.value()));
    ASSERT_TRUE(cache.plan.is_descriptor_delete());
    EXPECT_EQ(global(L"descriptor"), cache.plan.descriptor);
    EXPECT_EQ(Value::None(), erase(second.value()));
    EXPECT_EQ(Value::from_smi(42),
              first.value().get_ptr<Object>()->get_own_property(stored));
    EXPECT_EQ(Value::from_smi(42),
              second.value().get_ptr<Object>()->get_own_property(stored));

    StackHeapRoot<ClassObject> base(context.thread(),
                                    native_cast<ClassObject>(global(L"Base")));
    auto name = interned_string(context.thread(), L"x");
    ASSERT_TRUE(
        base->set_own_property(context.thread(), name, global(L"replacement"))
            .value());
    EXPECT_FALSE(cache.matches(second.value()));
    EXPECT_EQ(Value::None(), erase(second.value()));
    EXPECT_EQ(global(L"replacement"), cache.plan.descriptor);
    EXPECT_EQ(Value::from_smi(51),
              second.value().get_ptr<Object>()->get_own_property(stored));
    EXPECT_EQ(Value::from_smi(42),
              first.value().get_ptr<Object>()->get_own_property(stored));

    ASSERT_TRUE(base->delete_own_property(context.thread(), name));
    EXPECT_FALSE(cache.matches(second.value()));
    EXPECT_EQ(Value::None(), erase(second.value()));
    EXPECT_TRUE(second.value()
                    .get_ptr<Object>()
                    ->get_own_property(name)
                    .is_not_present());
}

TEST(Interpreter, del_attr_invokes_property_deleter_with_precedence)
{
    test::FileRunner run(LR"(
class C:
    def get(self):
        return self.stored

    def remove(self, marker=42):
        del self.stored
        self.removed = marker
        return -1

obj = C()
obj.x = 20
obj.stored = 41

def erase(obj):
    del obj.x

C.x = property(C.get, fdel=C.remove)
erase(obj)
assert obj.removed == 42
assert not hasattr(obj, "stored")

C.x = property(C.get)
try:
    erase(obj)
except AttributeError:
    pass
else:
    assert False

class SetOnly:
    def __set__(self, obj, value):
        assert False

C.x = SetOnly()
try:
    erase(obj)
except AttributeError:
    pass
else:
    assert False
assert obj.x == 20

class BadDeleter:
    __delete__ = None

C.x = BadDeleter()
try:
    erase(obj)
except TypeError:
    pass
else:
    assert False
assert obj.x == 20
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter,
     descriptor_precedence_tracks_direct_and_inherited_hook_changes)
{
    test::FileRunner run(LR"(
class Base:
    pass

class Derived(Base):
    pass

descriptor = Derived()
class Owner:
    x = descriptor

obj = Owner()
obj.x = 10
assert obj.x == 10

def get(self, obj, owner):
    return 20

def put(self, obj, value):
    obj.saved = value

def remove(self, obj):
    del obj.saved

Base.__get__ = get
assert obj.x == 10
assert Owner().x == 20
Base.__set__ = put
assert obj.x == 20
obj.x = 30
assert obj.saved == 30

def replacement(self, obj, owner):
    return 40

Base.__get__ = replacement
assert obj.x == 40
del Base.__get__
assert obj.x == 10
assert Owner().x is descriptor
obj.x = 50
assert obj.saved == 50

Derived.__delete__ = remove
del Base.__set__
del obj.x
assert not hasattr(obj, "saved")
assert obj.x == 10
del Derived.__delete__
obj.x = 60
assert obj.x == 60
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, del_attr_does_not_cache_mutable_descriptor_type)
{
    test::FileRunner run(LR"(
class Candidate:
    pass

candidate = Candidate()
class C:
    x = candidate

def erase(obj):
    del obj.x

first = C()
second = C()
first.x = 10
second.x = 20
erase(first)
assert first.x is candidate

def deleter(self, receiver):
    assert self is candidate
    receiver.erased = True

Candidate.__delete__ = deleter
erase(second)
assert second.erased
assert second.x == 20
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, del_attr_deleter_reenters_and_propagates_exceptions)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class Replacement:
    def __delete__(self, obj):
        del obj.stored

class Original:
    def __delete__(self, obj):
        C.x = Replacement()
        erase(obj)
        raise ValueError("deleter exception")

class C:
    x = Original()

def erase(obj):
    del obj.x

obj = C()
obj.stored = [42]
try:
    erase(obj)
except ValueError as error:
    assert str(error) == "deleter exception"
else:
    assert False
assert not hasattr(obj, "stored")
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, setattr_and_delattr_invoke_descriptor_hooks)
{
    test::FileRunner run(LR"(
class C:
    def get(self):
        return self.stored

    def set(self, value):
        self.stored = value
        return 1

    def remove(self):
        del self.stored
        return 2

obj = C()
obj.x = 20
C.x = property(C.get, C.set, C.remove)
assert setattr(obj, "x", 42) is None
assert obj.x == 42
assert delattr(obj, "x") is None
assert not hasattr(obj, "stored")

class SetOnly:
    def __set__(self, obj, value):
        assert False

class DeleteOnly:
    def __delete__(self, obj):
        assert False

C.x = SetOnly()
try:
    delattr(obj, "x")
except AttributeError:
    pass
else:
    assert False

C.x = DeleteOnly()
try:
    setattr(obj, "x", 100)
except AttributeError:
    pass
else:
    assert False
assert obj.x == 20

class BadHooks:
    __set__ = None
    __delete__ = None

C.x = BadHooks()
try:
    setattr(obj, "x", 100)
except TypeError:
    pass
else:
    assert False
try:
    delattr(obj, "x")
except TypeError:
    pass
else:
    assert False
assert obj.x == 20
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, setattr_and_delattr_propagate_reentrant_exceptions)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class C:
    def set(self, value):
        setattr(self, "stored", value)
        raise ValueError("setter exception")

    def remove(self):
        delattr(self, "stored")
        raise LookupError("deleter exception")

    x = property(fset=set, fdel=remove)

obj = C()
try:
    setattr(obj, "x", [42])
except ValueError as error:
    assert str(error) == "setter exception"
else:
    assert False
assert obj.stored[0] == 42

try:
    delattr(obj, "x")
except LookupError as error:
    assert str(error) == "deleter exception"
else:
    assert False
assert not hasattr(obj, "stored")
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, getattr_and_hasattr_read_descriptors_once)
{
    test::FileRunner run(LR"(
class Descriptor:
    def __get__(self, obj, owner):
        return (self, obj, owner)

class Base:
    x = Descriptor()

class Child(Base):
    def get_value(self):
        self.calls = self.calls + 1
        return None

    value = property(get_value)

obj = Child()
obj.calls = 0
obj.slot = 42

desc = Base.x[0]
assert getattr(obj, "x") == (desc, obj, Child)
assert getattr(Child, "x") == (desc, None, Child)
assert getattr(Child, "value") is Child.value
assert getattr(obj, "slot") == 42

assert getattr(obj, "value", 9) is None
assert obj.calls == 1
assert hasattr(obj, "value")
assert obj.calls == 2
assert not hasattr(obj, "missing")
assert getattr(obj, "missing", 9) == 9

obj.x = 7
assert getattr(obj, "x") == 7
try:
    getattr(obj, "value", 1, 2)
except TypeError:
    pass
else:
    assert False
assert obj.calls == 2
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, getattr_and_hasattr_handle_descriptor_exceptions)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class Missing(AttributeError):
    pass

class C:
    def get_missing(self):
        self.calls = self.calls + 1
        raise Missing("from getter")

    def get_bad(self):
        raise ValueError("other error")

    missing = property(get_missing)
    bad = property(get_bad)

obj = C()
obj.calls = 0

assert getattr(obj, "missing", 42) == 42
assert obj.calls == 1
assert not hasattr(obj, "missing")
assert obj.calls == 2

try:
    getattr(obj, "missing")
except Missing as error:
    assert str(error) == "from getter"
else:
    assert False
assert obj.calls == 3

try:
    getattr(obj, "bad", 42)
except ValueError as error:
    assert str(error) == "other error"
else:
    assert False

try:
    hasattr(obj, "bad")
except ValueError:
    pass
else:
    assert False

try:
    hasattr(obj, 42)
except TypeError:
    pass
else:
    assert False
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, metaclass_descriptor_getter_receives_class_and_metaclass)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> code(context.thread(), context.compile_file(LR"(
class Descriptor:
    def __get__(self, obj, owner):
        return (self, obj, owner)

descriptor = Descriptor()

def meta_method(self):
    return self

def read(obj):
    return obj.x

def read_dynamic(obj):
    return getattr(obj, "x")
)"));
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(code.get())
                     .is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), code.get(),
            interned_string(context.thread(), name));
    };
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    StackHeapRoot<ClassObject> meta{
        context.thread(),
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), context.vm().type_class(),
            interned_string(context.thread(), L"Meta"),
            ClassObject::class_inline_storage_slot_count,
            context.vm().type_class(), NativeLayoutId::ClassObject)};
    StackHeapRoot<ClassObject> cls{
        context.thread(),
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), meta.get(),
            interned_string(context.thread(), L"C"), 2,
            context.vm().object_class(), NativeLayoutId::Instance)};
    ASSERT_TRUE(meta->set_own_property(context.thread(),
                                       interned_string(context.thread(), L"x"),
                                       global(L"descriptor"))
                    .value());

    for(const wchar_t *name: {L"read", L"read_dynamic"})
    {
        Value function = global(name);
        ASSERT_TRUE(has_native_layout<Function>(function));
        Value result = context.thread()->call_clovervm_function(
            TValue<Function>::from_value_assumed(function),
            Value::from_oop(cls.get()));
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        const Tuple *arguments = native_cast<Tuple>(result);
        ASSERT_EQ(3u, arguments->size());
        EXPECT_EQ(global(L"descriptor"), arguments->item_unchecked(0));
        EXPECT_EQ(Value::from_oop(cls.get()), arguments->item_unchecked(1));
        EXPECT_EQ(Value::from_oop(meta.get()), arguments->item_unchecked(2));
    }

    Value read = global(L"read");
    ASSERT_TRUE(has_native_layout<Function>(read));
    const auto &caches = read.get_ptr<Function>()
                             ->code_object.extract()
                             ->inline_caches.attribute_read_caches;
    ASSERT_EQ(1u, caches.size());
    EXPECT_EQ(nullptr, caches[0].lookup_validity_cell);

    ASSERT_TRUE(meta->set_own_property(context.thread(),
                                       interned_string(context.thread(), L"x"),
                                       global(L"meta_method"))
                    .value());
    AttributeReadDescriptor binding = resolve_attr_value_read_descriptor(
        context.thread(), Value::from_oop(cls.get()),
        interned_string(context.thread(), L"x"));
    EXPECT_EQ(AttributeReadPlanKind::BindFunctionReceiver, binding.plan.kind);
    EXPECT_EQ(AttributeReadPlanPath::MetaclassChain, binding.plan.path);
    EXPECT_FALSE(binding.is_cacheable());
    for(const wchar_t *name: {L"read", L"read_dynamic"})
    {
        Value function = global(name);
        Value result = context.thread()->call_clovervm_function(
            TValue<Function>::from_value_assumed(function),
            Value::from_oop(cls.get()));
        ASSERT_TRUE(has_native_layout<BoundMethod>(result));
        auto *bound = native_cast<BoundMethod>(result);
        EXPECT_EQ(global(L"meta_method"), bound->callable());
        EXPECT_EQ(Value::from_oop(cls.get()), bound->receiver());
    }
}

TEST(Interpreter, intrinsic_registration_preserves_public_names)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
import builtins
for name in ("isinstance", "issubclass", "setattr", "delattr", "callable",
             "bin", "oct", "hex", "ord", "chr", "range", "__import__"):
    fn = getattr(builtins, name)
    assert fn.__name__ == fn.__qualname__ == name
    assert fn.__module__ == "builtins"

assert __import__("builtins") is builtins
assert list(range(3)) == [0, 1, 2]
assert list(range(2, 4)) == [2, 3]

class Child(list): pass
assert Child.append is list.append
assert Child.append.__qualname__ == "list.append"
assert str.__len__.__qualname__ == "str.__len__"
assert list.pop.__qualname__ == "list.pop"
assert list.pop([1, 2]) == 2

def check_methods(obj, names):
    methods = vars(obj.__class__)
    for name in names:
        assert methods[name].__name__ == name
        assert methods[name].__qualname__ == obj.__class__.__name__ + "." + name

for seq in ([], (), "", range(0), b"", bytearray()):
    check_methods(iter(seq), ("__iter__", "__next__"))
for view in ({}.keys(), {}.values(), {}.items()):
    check_methods(view, ("__len__", "__iter__"))
    check_methods(iter(view), ("__iter__", "__next__", "__length_hint__"))
True
)"));
}

TEST(Interpreter, generated_builtin_methods_use_declaring_class_names)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def check(owner, names):
    for name in names:
        fn = getattr(owner, name)
        assert fn.__name__ == name
        assert fn.__qualname__ == owner.__name__ + "." + name
        assert fn.__module__ is None

check(dict, ("__eq__", "__ne__", "__getitem__", "__contains__", "__setitem__",
             "__delitem__", "get", "setdefault", "pop"))
check(object, ("__ne__",))
check(bool, ("__new__",))
check(tuple, ("__new__",))
check(OSError, ("__new__", "__init__"))

class Child(dict): pass
assert Child.get is dict.get
assert Child.get.__qualname__ == "dict.get"
assert bool.__new__(bool) is False
assert tuple.__new__(tuple) == ()
d = {}
assert d.get("missing") is None
assert d.setdefault("k") is None
assert d.pop("k") is None
assert d.pop("missing", 42) == 42
True
)"));
}

TEST(Interpreter, intrinsic_registration_snapshots_module_names)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
import builtins
import _io
import _random

builtins.__name__ = "changed"
_io.__name__ = "changed"
_random.__name__ = "changed"
assert ord.__module__ == "builtins"
assert _io._decode_utf8_stream_chunk.__module__ == "_io"
for name in ("seed_from_int", "seed_from_entropy", "random", "getrandbits",
             "getstate", "restore_state"):
    fn = getattr(_random, name)
    assert fn.__module__ == "_random"
    assert fn.__qualname__ == name
assert list.append.__module__ is None
True
)"));
}

TEST(Interpreter, function_metadata_reads_share_receiver_slots)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
def read(fn):
    return fn.__name__, fn.__qualname__, fn.__module__

def source(): pass
native = list.append
assert source.__class__.__name__ == "function"
assert read(native) == ("append", "list.append", None)
assert read(source) == ("source", "source", "__main__")
assert repr(source) == "<function source>"
assert repr(native) == "<function object>"
for fn in (source, native):
    for field in ("__name__", "__qualname__", "__module__"):
        assert vars(fn)[field] == getattr(fn, field)
        try:
            setattr(fn, field, "changed")
            raise AssertionError
        except AttributeError:
            pass
        try:
            delattr(fn, field)
            raise AssertionError
        except AttributeError:
            pass
        try:
            vars(fn)[field] = "changed"
            raise AssertionError
        except TypeError:
            pass
assert read(native) == ("append", "list.append", None)
assert read(source) == ("source", "source", "__main__")
)")};
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(module.get())
                     .is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), module.get(),
            interned_string(context.thread(), name));
    };
    auto *reader = native_cast<Function>(global(L"read"));
    const auto &caches =
        reader->code_object.extract()->inline_caches.attribute_read_caches;
    ASSERT_EQ(3u, caches.size());
    for(const auto &cache: caches)
    {
        EXPECT_TRUE(cache.matches(global(L"source")));
        EXPECT_TRUE(cache.matches(global(L"native")));
        EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, cache.plan.kind);
        EXPECT_EQ(nullptr, cache.plan.storage_owner);
    }
}

TEST(Interpreter, function_metadata_rejects_direct_mutation)
{
    expect_python_error(L"def f(): pass\nf.__name__ = 'other'\n",
                        L"AttributeError", L"cannot assign attribute");
    expect_python_error(L"def f(): pass\ndel f.__module__\n", L"AttributeError",
                        L"");
    expect_python_error(L"def f(): pass\nf.__class__.__repr__(1)\n",
                        L"TypeError",
                        L"function.__repr__ expects a function receiver");
}

TEST(Interpreter, function_metadata_survives_every_safepoint_reclamation)
{
    test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def rename_module():
    global __name__
    __name__ = 42
    return 3

def factory(x):
    def captured():
        return x
    def both(y=rename_module()):
        return x + y
    def defaults(callback=lambda: 7):
        return callback
    return captured, both, defaults

functions = factory(4)
assert factory.__module__ == functions[0].__module__ == "__main__"
assert functions[1].__module__ == functions[2].__module__ == 42
assert functions[0]() == 4 and functions[1]() == 7 and functions[2]()() == 7
assert functions[1].__qualname__ == "factory.<locals>.both"
assert functions[2]().__name__ == "<lambda>"
assert functions[2]().__qualname__ == "factory.<locals>.<lambda>"
second = factory(8)[0]
assert second.__code__ is functions[0].__code__
assert second.__module__ == 42 and functions[0].__module__ == "__main__"

class Outer:
    class Inner:
        def method(self):
            return lambda: 1

assert Outer.Inner.method.__qualname__ == "Outer.Inner.method"
assert repr(Outer.Inner().method()) == "<function Outer.Inner.method.<locals>.<lambda>>"
del __name__
assert (lambda: None).__module__ is None
True
)"));
}

TEST(Interpreter, function_reads_cache_binding_and_return_bound_methods)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    ThreadState *thread = context.thread();
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
def original(self):
    return self

class C:
    f = original

first = C()
second = C()

def read(obj):
    return obj.f
)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };
    StackRoot<TValue<Function>> reader(
        thread, TValue<Function>::from_value_assumed(global(L"read")));
    auto &cache = reader.extract()
                      ->code_object.extract()
                      ->inline_caches.attribute_read_caches.at(0);
    EXPECT_FALSE(cache.matches(global(L"first")));
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    for(const wchar_t *name: {L"first", L"second"})
    {
        Value value =
            thread->call_clovervm_function(reader.value(), global(name));
        ASSERT_TRUE(has_native_layout<BoundMethod>(value));
        auto *bound = native_cast<BoundMethod>(value);
        EXPECT_EQ(global(L"original"), bound->callable());
        EXPECT_EQ(global(name), bound->receiver());
        EXPECT_TRUE(cache.matches(global(L"second")));
        EXPECT_EQ(AttributeReadPlanKind::BindFunctionReceiver, cache.plan.kind);
        EXPECT_TRUE(has_native_layout<Function>(cache.plan.constant_or_getter));
    }
}

TEST(Interpreter,
     staticmethod_reads_cache_the_getter_and_invalidate_on_replacement)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> code{context.thread(), context.compile_file(LR"(
def make_wrapper():
    return staticmethod([41])

class C:
    value = make_wrapper()

o = C()
replacement = staticmethod(42)

def read(obj):
    return obj.value
)")};
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(code.get())
                     .is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), code.get(),
            interned_string(context.thread(), name));
    };
    StackRoot<TValue<Function>> reader(
        context.thread(),
        TValue<Function>::from_value_assumed(global(L"read")));
    StackRoot<> receiver(context.thread(), global(L"o"));
    auto &cache = reader.extract()
                      ->code_object.extract()
                      ->inline_caches.attribute_read_caches.at(0);
    auto getter = [&] {
        return context.thread()
            ->class_for_native_layout(NativeLayoutId::StaticMethod)
            ->get_own_property(interned_string(context.thread(), L"__get__"));
    };
    auto read = [&] {
        return context.thread()->call_clovervm_function(reader.value(),
                                                        receiver.value());
    };

    EXPECT_FALSE(cache.matches(receiver.value()));
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    StackRoot<> first(context.thread(), read());
    ASSERT_TRUE(has_native_layout<List>(first.raw_value()));
    ASSERT_TRUE(cache.matches(receiver.value()));
    EXPECT_EQ(AttributeReadPlanKind::StaticMethodGet, cache.plan.kind);
    EXPECT_EQ(getter(), cache.plan.constant_or_getter);
    Value second = read();
    EXPECT_EQ(first.raw_value(), second);

    auto *cls = native_cast<ClassObject>(global(L"C"));
    ASSERT_TRUE(
        cls->set_own_property(context.thread(),
                              interned_string(context.thread(), L"value"),
                              global(L"replacement"))
            .value());
    EXPECT_FALSE(cache.matches(receiver.value()));
    EXPECT_EQ(Value::from_smi(42), read());
    EXPECT_TRUE(cache.matches(receiver.value()));
}

TEST(Interpreter,
     classmethod_caches_inherited_lookup_and_binds_the_derived_class)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> code{context.thread(), context.compile_file(LR"(
def original(cls):
    return 1

def replacement(cls):
    return 2

class Base:
    f = classmethod(original)

class Derived(Base):
    pass

o = Derived()
new_descriptor = classmethod(replacement)

def read(obj):
    return obj.f
)")};
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(code.get())
                     .is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), code.get(),
            interned_string(context.thread(), name));
    };
    StackRoot<TValue<Function>> reader(
        context.thread(),
        TValue<Function>::from_value_assumed(global(L"read")));
    StackRoot<> receiver(context.thread(), global(L"o"));
    auto &cache = reader.extract()
                      ->code_object.extract()
                      ->inline_caches.attribute_read_caches.at(0);
    auto check_read = [&](const wchar_t *expected_function) {
        Value result = context.thread()->call_clovervm_function(
            reader.value(), receiver.value());
        ASSERT_TRUE(has_native_layout<BoundMethod>(result));
        auto *bound = native_cast<BoundMethod>(result);
        EXPECT_EQ(global(expected_function), bound->callable());
        EXPECT_EQ(global(L"Derived"), bound->receiver());
    };

    EXPECT_FALSE(cache.matches(receiver.value()));
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    check_read(L"original");
    ASSERT_TRUE(cache.matches(receiver.value()));
    EXPECT_EQ(AttributeReadPlanKind::NonDataDescriptorGet, cache.plan.kind);
    check_read(L"original");

    auto *base = native_cast<ClassObject>(global(L"Base"));
    ASSERT_TRUE(base->set_own_property(context.thread(),
                                       interned_string(context.thread(), L"f"),
                                       global(L"new_descriptor"))
                    .value());
    EXPECT_FALSE(cache.matches(receiver.value()));
    check_read(L"replacement");
    EXPECT_TRUE(cache.matches(receiver.value()));
}

TEST(Interpreter, instance_descriptor_getter_propagates_call_and_body_errors)
{
    test::FileRunner run(LR"(
class WrongArity:
    def __get__(self, obj):
        assert False

class Raises:
    def __get__(self, obj, owner):
        raise ValueError("getter failed")

class Unsupported:
    __get__ = 7

class C:
    wrong = WrongArity()
    raises = Raises()
    unsupported = Unsupported()

obj = C()
try:
    obj.wrong
except TypeError as error:
    assert str(error) == "wrong number of arguments"
else:
    assert False

try:
    obj.raises
except ValueError as error:
    assert str(error) == "getter failed"
else:
    assert False

try:
    obj.unsupported
except TypeError as error:
    assert str(error) == "object is not callable"
else:
    assert False
)");
    EXPECT_EQ(Value::None(), run.return_value);
}

TEST(Interpreter, descriptor_callable_resolution_handles_long_finite_chains)
{
    test::FileRunner run(LR"(
class Item:
    def __init__(self, depth):
        self.depth = depth

class Descriptor:
    def __get__(self, obj, owner):
        if obj.depth == 0:
            return 42
        return getattr(Item(obj.depth - 1), "value")

Item.value = Descriptor()
assert getattr(Item(155), "value") == 42
assert hasattr(Item(155), "value")

class Leaf:
    def __call__(self):
        return 42

target = Leaf()
for i in range(155):
    class Link:
        pass
    Link.__call__ = target
    target = Link()

assert target() == 42
)");
    EXPECT_FALSE(run.return_value.is_exception_marker());
}

TEST(Interpreter, instance_descriptor_getter_reenters_under_reclamation)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
def pair(temporary, value):
    return (temporary, value)

def read(obj):
    return pair([7], obj.x)

class Replacement:
    def __get__(self, obj, owner):
        return 42

class Original:
    def __init__(self):
        self.marker = 23

    def __get__(self, *args, **kwargs):
        assert len(args) == 2
        assert args[1] is C
        assert not kwargs
        C.x = Replacement()
        assert read(args[0]) == ([7], 42)
        return self.marker

class C:
    x = Original()

obj = C()
assert read(obj) == ([7], 23)
assert read(obj) == ([7], 42)
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, cached_class_chain_attribute_read_observes_mro_mutations)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> base_name(
        test_context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> mid_name(
        test_context.vm().get_or_create_interned_string_value(L"Mid"));
    TValue<String> leaf_name(
        test_context.vm().get_or_create_interned_string_value(L"Leaf"));
    TValue<String> value_name(
        test_context.vm().get_or_create_interned_string_value(L"value"));

    StackHeapRoot<ClassObject> base{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), base_name, 4,
            test_context.vm().object_class(), NativeLayoutId::Instance)};
    StackHeapRoot<ClassObject> mid{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), mid_name, 4, base.get(),
            NativeLayoutId::Instance)};
    StackHeapRoot<ClassObject> leaf{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), leaf_name, 4, mid.get(),
            NativeLayoutId::Instance)};
    StackHeapRoot<Instance> obj{
        test_context.thread(),
        test_context.thread()->make_internal_raw<Instance>(leaf.get())};

    ASSERT_TRUE(base->set_own_property(test_context.thread(), value_name,
                                       Value::from_smi(1))
                    .value());

    StackHeapRoot<CodeObject> read_code{
        test_context.thread(), test_context.compile_file(L"obj.value\n")};
    store_global_to_module_for_test(test_context, read_code.get(), L"obj",
                                    Value::from_oop(obj.get()));

    EXPECT_EQ(Value::from_smi(1),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(base->set_own_property(test_context.thread(), value_name,
                                       Value::from_smi(2))
                    .value());
    EXPECT_EQ(Value::from_smi(2),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(mid->set_own_property(test_context.thread(), value_name,
                                      Value::from_smi(3))
                    .value());
    EXPECT_EQ(Value::from_smi(3),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(leaf->set_own_property(test_context.thread(), value_name,
                                       Value::from_smi(4))
                    .value());
    EXPECT_EQ(Value::from_smi(4),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(obj->set_own_property(test_context.thread(), value_name,
                                      Value::from_smi(5))
                    .value());
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(base->set_own_property(test_context.thread(), value_name,
                                       Value::from_smi(6))
                    .value());
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(obj->delete_own_property(test_context.thread(), value_name));
    EXPECT_EQ(Value::from_smi(4),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(leaf->delete_own_property(test_context.thread(), value_name));
    EXPECT_EQ(Value::from_smi(3),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(mid->delete_own_property(test_context.thread(), value_name));
    EXPECT_EQ(Value::from_smi(6),
              test_context.thread()->run_clovervm_code_object(read_code.get()));
}

TEST(Interpreter, positional_method_preserves_pair_across_argument_mutation)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def replacement(first, second, third):
    return "replacement", first, second, third

class Receiver:
    def method(self, first, second, third):
        return self, first, second, third

    def replace(self, value):
        self.method = replacement
        return value

def invoke(obj, other):
    return obj.method(obj, obj.replace(other), (obj := other))

original = Receiver()
other = Receiver()
assert invoke(original, other) == (original, original, other, other)
assert invoke(original, other) == ("replacement", original, other, other)
True
)"));
}

TEST(Interpreter, positional_method_lookup_precedes_raising_argument)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
events = []

class Descriptor:
    def __get__(self, obj, owner):
        events.append("lookup")
        return target

class Receiver:
    method = Descriptor()

    def fail(self):
        events.append("fail")
        raise ValueError

def target(*args):
    events.append("called")

obj = Receiver()
try:
    obj.method(events.append("first"), obj.fail(), events.append("last"))
except ValueError:
    events.append("caught")
assert events == ["lookup", "first", "fail", "caught"]
True
)"));
}

TEST(Interpreter, cached_direct_method_call_observes_mro_mutations)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> base_name(
        test_context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> mid_name(
        test_context.vm().get_or_create_interned_string_value(L"Mid"));
    TValue<String> leaf_name(
        test_context.vm().get_or_create_interned_string_value(L"Leaf"));
    TValue<String> method_name(
        test_context.vm().get_or_create_interned_string_value(L"method"));

    StackHeapRoot<ClassObject> base{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), base_name, 4,
            test_context.vm().object_class(), NativeLayoutId::Instance)};
    StackHeapRoot<ClassObject> mid{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), mid_name, 4, base.get(),
            NativeLayoutId::Instance)};
    StackHeapRoot<ClassObject> leaf{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), leaf_name, 4, mid.get(),
            NativeLayoutId::Instance)};
    StackHeapRoot<Instance> obj{
        test_context.thread(),
        test_context.thread()->make_internal_raw<Instance>(leaf.get())};

    test_context.vm().request_collection(cl::CollectionKind::Full);

    StackRoot<> base_method_1(test_context.thread(),
                              make_test_function(test_context, L"base_method_1",
                                                 L"def base_method_1(self):\n"
                                                 L"    return 1\n"));
    StackRoot<> base_method_2(test_context.thread(),
                              make_test_function(test_context, L"base_method_2",
                                                 L"def base_method_2(self):\n"
                                                 L"    return 2\n"));
    StackRoot<> mid_method(test_context.thread(),
                           make_test_function(test_context, L"mid_method",
                                              L"def mid_method(self):\n"
                                              L"    return 3\n"));
    StackRoot<> leaf_method(test_context.thread(),
                            make_test_function(test_context, L"leaf_method",
                                               L"def leaf_method(self):\n"
                                               L"    return 4\n"));
    StackRoot<> own_method(test_context.thread(),
                           make_test_function(test_context, L"own_method",
                                              L"def own_method():\n"
                                              L"    return 5\n"));

    ASSERT_TRUE(base->set_own_property(test_context.thread(), method_name,
                                       base_method_1.value())
                    .value());

    StackHeapRoot<CodeObject> call_code{
        test_context.thread(), test_context.compile_file(L"obj.method()\n")};
    store_global_to_module_for_test(test_context, call_code.get(), L"obj",
                                    Value::from_oop(obj.get()));

    EXPECT_EQ(Value::from_smi(1),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(base->set_own_property(test_context.thread(), method_name,
                                       base_method_2.value())
                    .value());
    EXPECT_EQ(Value::from_smi(2),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(mid->set_own_property(test_context.thread(), method_name,
                                      mid_method.value())
                    .value());
    EXPECT_EQ(Value::from_smi(3),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(leaf->set_own_property(test_context.thread(), method_name,
                                       leaf_method.value())
                    .value());
    EXPECT_EQ(Value::from_smi(4),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(obj->set_own_property(test_context.thread(), method_name,
                                      own_method.value())
                    .value());
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(base->set_own_property(test_context.thread(), method_name,
                                       base_method_1.value())
                    .value());
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(obj->delete_own_property(test_context.thread(), method_name));
    EXPECT_EQ(Value::from_smi(4),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(leaf->delete_own_property(test_context.thread(), method_name));
    EXPECT_EQ(Value::from_smi(3),
              test_context.thread()->run_clovervm_code_object(call_code.get()));

    EXPECT_TRUE(mid->delete_own_property(test_context.thread(), method_name));
    EXPECT_EQ(Value::from_smi(1),
              test_context.thread()->run_clovervm_code_object(call_code.get()));
}

TEST(Interpreter, cached_attribute_stores_invalidate_class_chain_reads)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> base_name(
        test_context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> mid_name(
        test_context.vm().get_or_create_interned_string_value(L"Mid"));
    TValue<String> leaf_name(
        test_context.vm().get_or_create_interned_string_value(L"Leaf"));
    TValue<String> value_name(
        test_context.vm().get_or_create_interned_string_value(L"value"));

    StackHeapRoot<ClassObject> base{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), base_name, 4,
            test_context.vm().object_class(), NativeLayoutId::Instance)};
    StackHeapRoot<ClassObject> mid{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), mid_name, 4, base.get(),
            NativeLayoutId::Instance)};
    StackHeapRoot<ClassObject> leaf{
        test_context.thread(),
        test_context.thread()->make_internal_raw<ClassObject>(
            test_context.thread(), leaf_name, 4, mid.get(),
            NativeLayoutId::Instance)};
    StackHeapRoot<Instance> obj{
        test_context.thread(),
        test_context.thread()->make_internal_raw<Instance>(leaf.get())};

    ASSERT_TRUE(base->set_own_property(test_context.thread(), value_name,
                                       Value::from_smi(1))
                    .value());

    StackHeapRoot<CodeObject> read_code{
        test_context.thread(), test_context.compile_file(L"obj.value\n")};
    store_global_to_module_for_test(test_context, read_code.get(), L"obj",
                                    Value::from_oop(obj.get()));
    EXPECT_EQ(Value::from_smi(1),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    StackHeapRoot<CodeObject> base_store_code{
        test_context.thread(),
        test_context.compile_file(L"Base.value = new_value\n"
                                  L"obj.value\n")};
    store_global_to_module_for_test(test_context, base_store_code.get(),
                                    L"Base", Value::from_oop(base.get()));
    store_global_to_module_for_test(test_context, base_store_code.get(), L"obj",
                                    Value::from_oop(obj.get()));

    store_global_to_module_for_test(test_context, base_store_code.get(),
                                    L"new_value", Value::from_smi(2));
    EXPECT_EQ(
        Value::from_smi(2),
        test_context.thread()->run_clovervm_code_object(base_store_code.get()));
    EXPECT_EQ(Value::from_smi(2),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    CodeObject *mid_store_code =
        test_context.compile_file(L"Mid.value = new_value\n"
                                  L"obj.value\n");
    store_global_to_module_for_test(test_context, mid_store_code, L"Mid",
                                    Value::from_oop(mid.get()));
    store_global_to_module_for_test(test_context, mid_store_code, L"obj",
                                    Value::from_oop(obj.get()));

    store_global_to_module_for_test(test_context, mid_store_code, L"new_value",
                                    Value::from_smi(3));
    EXPECT_EQ(Value::from_smi(3),
              test_context.thread()->run_clovervm_code_object(mid_store_code));
    EXPECT_EQ(Value::from_smi(3),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    CodeObject *leaf_store_code =
        test_context.compile_file(L"Leaf.value = new_value\n"
                                  L"obj.value\n");
    store_global_to_module_for_test(test_context, leaf_store_code, L"Leaf",
                                    Value::from_oop(leaf.get()));
    store_global_to_module_for_test(test_context, leaf_store_code, L"obj",
                                    Value::from_oop(obj.get()));

    store_global_to_module_for_test(test_context, leaf_store_code, L"new_value",
                                    Value::from_smi(4));
    EXPECT_EQ(Value::from_smi(4),
              test_context.thread()->run_clovervm_code_object(leaf_store_code));
    EXPECT_EQ(Value::from_smi(4),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    CodeObject *self_store_code =
        test_context.compile_file(L"obj.value = new_value\n"
                                  L"obj.value\n");
    store_global_to_module_for_test(test_context, self_store_code, L"obj",
                                    Value::from_oop(obj.get()));

    store_global_to_module_for_test(test_context, self_store_code, L"new_value",
                                    Value::from_smi(5));
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(self_store_code));
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    store_global_to_module_for_test(test_context, base_store_code.get(),
                                    L"new_value", Value::from_smi(6));
    EXPECT_EQ(
        Value::from_smi(5),
        test_context.thread()->run_clovervm_code_object(base_store_code.get()));
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(read_code.get()));

    EXPECT_TRUE(obj->delete_own_property(test_context.thread(), value_name));
    EXPECT_EQ(Value::from_smi(4),
              test_context.thread()->run_clovervm_code_object(read_code.get()));
}

TEST(Interpreter, class_definition_rejects_non_class_base)
{
    expect_python_error(L"Base = 1\n"
                        L"class Derived(Base):\n"
                        L"    pass\n",
                        L"TypeError", L"class bases must be class objects");
}

TEST(Interpreter, class_definition_rejects_duplicate_base)
{
    expect_python_error(L"class Base:\n"
                        L"    pass\n"
                        L"class Derived(Base, Base):\n"
                        L"    pass\n",
                        L"TypeError", L"duplicate base class");
}

TEST(Interpreter, class_definition_rejects_inconsistent_c3_mro)
{
    expect_python_error(L"class X:\n"
                        L"    pass\n"
                        L"class Y:\n"
                        L"    pass\n"
                        L"class A(X, Y):\n"
                        L"    pass\n"
                        L"class B(Y, X):\n"
                        L"    pass\n"
                        L"class C(A, B):\n"
                        L"    pass\n",
                        L"TypeError",
                        L"cannot create a consistent method resolution order");
}

TEST(Interpreter, class_call_rejects_arguments)
{
    expect_python_error(L"class Cls:\n"
                        L"    pass\n"
                        L"Cls(1)\n",
                        L"TypeError", L"wrong number of arguments");
}

TEST(Interpreter, return_in_class_body_is_rejected)
{
    expect_python_error(L"class Cls:\n"
                        L"    return 1\n",
                        L"SyntaxError", L"'return' outside function");
}

TEST(Interpreter, return_in_module_body_is_rejected)
{
    expect_python_error(L"return\n", L"SyntaxError",
                        L"'return' outside function");
}

TEST(Interpreter, statement_validation_respects_body_and_loop_boundaries)
{
    struct Case
    {
        const wchar_t *source;
        const wchar_t *message;
    };
    for(const auto &[source, message]:
        {Case{L"if False:\n    return 1\n", L"'return' outside function"},
         Case{L"def f():\n    class C:\n        return 1\n",
              L"'return' outside function"},
         Case{L"while False:\n    def f():\n        break\n",
              L"'break' outside loop"},
         Case{L"for i in range(0):\n    class C:\n        with None:\n"
              L"            continue\n",
              L"'continue' not properly in loop"},
         Case{L"while False:\n    pass\nelse:\n    break\n",
              L"'break' outside loop"},
         Case{L"for i in range(0):\n    pass\nelse:\n    continue\n",
              L"'continue' not properly in loop"},
         Case{L"try:\n    pass\nexcept Exception:\n    break\n",
              L"'break' outside loop"},
         Case{L"def f():\n    if False:\n        from math import *\n",
              L"import * only allowed at module level"}})
    {
        SCOPED_TRACE(source);
        expect_python_error(source, L"SyntaxError", message);
    }
}

TEST(Interpreter, inner_loop_else_can_break_outer_loop_through_finally)
{
    test::FileRunner file_runner(LR"(
if False:
    from math import *

for outer in range(2):
    for inner in range(0):
        pass
    else:
        try:
            break
        finally:
            cleaned_up = 1
    assert False

outer == 0 and cleaned_up == 1
)");
    EXPECT_EQ(Value::True(), file_runner.return_value);
}

TEST(Interpreter, global_statement_makes_function_delete_global)
{
    expect_python_error(L"a = 10\n"
                        L"def f():\n"
                        L"    global a\n"
                        L"    del a\n"
                        L"f()\n"
                        L"a\n",
                        L"NameError", L"name 'a' is not defined");
}

TEST(Interpreter, global_statement_rejects_parameter_conflict)
{
    expect_python_error(L"def f(value):\n"
                        L"    global value\n",
                        L"SyntaxError", L"name is parameter and global");
}

TEST(Interpreter, global_statement_rejects_prior_function_read)
{
    expect_python_error(L"def f():\n"
                        L"    value\n"
                        L"    global value\n",
                        L"SyntaxError",
                        L"name is used prior to global declaration");
}

TEST(Interpreter, global_statement_rejects_prior_function_assignment)
{
    expect_python_error(L"def f():\n"
                        L"    value = 1\n"
                        L"    global value\n",
                        L"SyntaxError",
                        L"name is assigned to before global declaration");
}

TEST(Interpreter, global_statement_rejects_prior_function_delete)
{
    expect_python_error(L"def f():\n"
                        L"    del value\n"
                        L"    global value\n",
                        L"SyntaxError",
                        L"name is assigned to before global declaration");
}

TEST(Interpreter, module_global_statement_rejects_prior_read)
{
    expect_python_error(L"value\n"
                        L"global value\n",
                        L"SyntaxError",
                        L"name is used prior to global declaration");
}

TEST(Interpreter, module_global_statement_rejects_prior_assignment)
{
    expect_python_error(L"value = 1\n"
                        L"global value\n",
                        L"SyntaxError",
                        L"name is assigned to before global declaration");
}

TEST(Interpreter, global_statement_rejects_annotated_name)
{
    expect_python_error(L"def f():\n"
                        L"    global value\n"
                        L"    value: int\n",
                        L"SyntaxError", L"annotated name can't be global");
}

TEST(Interpreter, bare_function_annotation_binds_an_unassigned_local)
{
    expect_python_error(L"value = 4\n"
                        L"def f():\n"
                        L"    value: int\n"
                        L"    return value\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'value' where it is not "
                        L"associated with a value");
}

TEST(Interpreter, global_statement_rejects_prior_parenthesized_annotation_store)
{
    expect_python_error(L"def f():\n"
                        L"    (value): int = 7\n"
                        L"    global value\n",
                        L"SyntaxError",
                        L"name is assigned to before global declaration");
    expect_python_error(L"(value): int = 7\n"
                        L"global value\n",
                        L"SyntaxError",
                        L"name is assigned to before global declaration");
    expect_python_error(L"class C:\n"
                        L"    (value): int = 7\n"
                        L"    global value\n",
                        L"SyntaxError",
                        L"name is assigned to before global declaration");
}

TEST(Interpreter, nonlocal_updates_and_deletes_forwarded_cells)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def outer(x, y):
    def read():
        return x, y
    def middle():
        def write(value):
            (x): UnresolvedAnnotation
            nonlocal x, y
            (x): UnresolvedAnnotation = value
            y = value + 1
        def remove():
            nonlocal x
            del x
        return write, remove
    methods = middle()
    return read, methods[0], methods[1]

first = outer(1, 2)
second = outer(3, 4)
first[1](37)
assert first[0]() == (37, 38)
assert second[0]() == (3, 4)
first[2]()
try:
    first[0]()
    assert False
except NameError:
    pass
first[1](71)
assert first[0]() == (71, 72)
True
)"));
}

TEST(Interpreter, nonlocal_declaration_alone_captures_a_cell)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    Value outer = make_test_function(context, L"outer", LR"(
def outer(x):
    def middle():
        def leaf():
            nonlocal x
            pass
        return leaf
    return middle
)");
    StackRoot<Value> middle(
        thread,
        thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(outer), Value::from_smi(37)));
    ASSERT_TRUE(has_native_layout<Function>(middle.value()));
    StackRoot<Value> leaf(
        thread, thread->call_clovervm_function(
                    TValue<Function>::from_value_assumed(middle.value())));
    ASSERT_TRUE(has_native_layout<Function>(leaf.value()));
    auto middle_closure = native_cast<Function>(middle.value())->closure();
    auto leaf_closure = native_cast<Function>(leaf.value())->closure();
    ASSERT_TRUE(middle_closure.has_value());
    ASSERT_TRUE(leaf_closure.has_value());
    Value cell = leaf_closure.value().extract()->item_unchecked(0);
    EXPECT_EQ(middle_closure.value().extract()->item_unchecked(0), cell);
    ASSERT_TRUE(has_native_layout<Cell>(cell));
    EXPECT_EQ(Value::from_smi(37), native_cast<Cell>(cell)->value());
}

TEST(Interpreter, nonlocal_validates_declarations_in_source_order)
{
    struct Case
    {
        const wchar_t *body;
        const wchar_t *message;
    };
    for(const auto &[body, message]:
        {Case{L"        x\n        nonlocal x\n",
              L"name 'x' is used prior to nonlocal declaration"},
         Case{L"        x = x\n        nonlocal x\n",
              L"name 'x' is used prior to nonlocal declaration"},
         Case{L"        x += 1\n        nonlocal x\n",
              L"name 'x' is assigned to before nonlocal declaration"},
         Case{L"        del x\n        nonlocal x\n",
              L"name 'x' is assigned to before nonlocal declaration"},
         Case{L"        (x): int = 1\n        nonlocal x\n",
              L"name 'x' is assigned to before nonlocal declaration"},
         Case{L"        x: int\n        nonlocal x\n",
              L"annotated name 'x' can't be nonlocal"},
         Case{L"        nonlocal x\n        x: int\n",
              L"annotated name 'x' can't be nonlocal"},
         Case{L"        global x\n        nonlocal x\n",
              L"name 'x' is nonlocal and global"},
         Case{L"        nonlocal x\n        global x\n",
              L"name 'x' is nonlocal and global"}})
    {
        std::wstring source = L"def outer(x):\n    def inner():\n";
        source += body;
        expect_python_error(source.c_str(), L"SyntaxError", message);
    }
    expect_python_error(L"def outer(x):\n"
                        L"    def inner(x):\n"
                        L"        nonlocal x\n",
                        L"SyntaxError", L"name 'x' is parameter and nonlocal");
}

TEST(Interpreter, nonlocal_requires_an_enclosing_function_binding)
{
    expect_python_error(L"nonlocal x\n", L"SyntaxError",
                        L"nonlocal declaration not allowed at module level");
    expect_python_error(L"x = 1\n"
                        L"def inner():\n"
                        L"    nonlocal x\n",
                        L"SyntaxError", L"no binding for nonlocal 'x' found");
    expect_python_error(L"def outer(x):\n"
                        L"    def middle():\n"
                        L"        global x\n"
                        L"        def inner():\n"
                        L"            nonlocal x\n",
                        L"SyntaxError", L"no binding for nonlocal 'x' found");
    expect_python_error(L"def outer(x):\n"
                        L"    class C:\n"
                        L"        nonlocal x\n",
                        L"SyntaxError",
                        L"closures across class bodies are not supported");
    expect_python_error(L"def outer(x):\n"
                        L"    class C:\n"
                        L"        def method(self):\n"
                        L"            nonlocal x\n",
                        L"SyntaxError",
                        L"closures across class bodies are not supported");
}

TEST(Interpreter, name_error)
{
    expect_python_error(L"missing_name\n", L"NameError",
                        L"name 'missing_name' is not defined");
}

TEST(Interpreter, call_shape_hit_reuses_cached_target_until_cell_invalidates)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> module(context.thread(), context.compile_file(LR"(
def target(value):
    return value + 1
def positional(f):
    return f(4)
def keyword(f):
    return f(value=4)
)"));
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(module.get())
                     .is_exception_marker());
    auto function = [&](const wchar_t *name) {
        return TValue<Function>::from_value_assumed(
            load_global_from_module_for_test(
                context.thread(), module.get(),
                interned_string(context.thread(), name)));
    };
    StackRoot<TValue<Function>> target(context.thread(), function(L"target"));
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    // The resolver emits exact guards, so seed a shape guard to exercise
    // replay.
    auto check_shape_replay = [&](Borrowed<TValue<Function>> invoke,
                                  auto &cache) {
        EXPECT_EQ(CallTargetGuardKind::Empty, cache.guard.kind);
        auto call = [&] {
            return context.thread()->call_clovervm_function(invoke.value(),
                                                            target.raw_value());
        };
        ASSERT_EQ(Value::from_smi(5), call());
        ASSERT_EQ(target.extract(), cache.guard.identity);
        EXPECT_EQ(CallTargetGuardKind::ExactCallable, cache.guard.kind);

        StackHeapRoot<ValidityCell> cell{
            context.thread(), context.thread()->make_internal_raw<ValidityCell>(
                                  ValidityCellDependencyMutability::Mutable)};
        StackHeapRoot<Shape> shape(context.thread(),
                                   target.extract()->get_shape());
        ensure_write_barrier(context.thread(),
                             invoke.value().extract()->code_object.extract());
        cache.guard = CallTargetGuard::receiver_shape(shape.get(), cell.get());
        ASSERT_EQ(Value::from_smi(5), call());
        EXPECT_EQ(shape.get(), cache.guard.identity);
        EXPECT_EQ(CallTargetGuardKind::ReceiverShape, cache.guard.kind);

        cell->invalidate();
        EXPECT_EQ(Value::from_smi(5), call());
        EXPECT_EQ(target.extract(), cache.guard.identity);
        EXPECT_EQ(CallTargetGuardKind::ExactCallable, cache.guard.kind);
        EXPECT_EQ(nullptr, cache.guard.validity_cell);
    };

    StackRoot<TValue<Function>> positional(context.thread(),
                                           function(L"positional"));
    auto &positional_caches = positional.extract()
                                  ->code_object.extract()
                                  ->inline_caches.function_call_caches;
    ASSERT_EQ(1u, positional_caches.size());
    check_shape_replay(positional.borrow(), positional_caches[0]);

    StackRoot<TValue<Function>> keyword(context.thread(), function(L"keyword"));
    auto &keyword_caches = keyword.extract()
                               ->code_object.extract()
                               ->inline_caches.keyword_call_caches;
    ASSERT_EQ(1u, keyword_caches.size());
    check_shape_replay(keyword.borrow(), keyword_caches[0]);
}

TEST(Interpreter, instance_call_shape_hit_binds_the_current_receiver)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> module(context.thread(), context.compile_file(LR"(
class Base:
    def __call__(self, *, offset):
        return self.marker + offset

class Callable(Base): pass
first = Callable()
second = Callable()
first.marker = 10
second.marker = 20

def invoke(obj):
    return obj(offset=3)
)"));
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(module.get())
                     .is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
            context.thread(), module.get(),
            interned_string(context.thread(), name));
    };
    StackRoot<TValue<Function>> invoke(
        context.thread(),
        TValue<Function>::from_value_assumed(global(L"invoke")));
    Value first = global(L"first");
    StackHeapRoot<Shape> shape(context.thread(), first.get_ptr()->get_shape());
    ASSERT_EQ(shape.get(), global(L"second").get_ptr()->get_shape());
    const auto &caches = invoke.extract()
                             ->code_object.extract()
                             ->inline_caches.keyword_call_caches;
    ASSERT_EQ(1u, caches.size());
    const KeywordCallInlineCache &cache = caches[0];
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_EQ(Value::from_smi(13),
              context.thread()->call_clovervm_function(invoke.value(), first));
    EXPECT_EQ(CallTargetGuardKind::ReceiverShape, cache.guard.kind);
    EXPECT_EQ(shape.get(), cache.guard.identity);
    ASSERT_NE(nullptr, cache.guard.validity_cell);
    EXPECT_EQ(ReceiverBinding::PrependCallable, cache.receiver_binding);
    const int32_t *destinations = cache.keyword_destinations.get();
    ASSERT_NE(nullptr, destinations);

    EXPECT_EQ(Value::from_smi(23), context.thread()->call_clovervm_function(
                                       invoke.value(), global(L"second")));
    // A miss allocates the replacement table before releasing this one.
    EXPECT_EQ(destinations, cache.keyword_destinations.get());
}

TEST(Interpreter, instance_call_forms_and_inherited_invalidation)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
class Fallback:
    def __call__(self, x=1, *, y=2):
        return self.tag - x - y

class Base(Fallback):
    def __call__(self, x=1, *, y=2):
        return self.tag + x + y

class Child(Base): pass
a = Child()
b = Child()
a.tag = 10
b.tag = 20
a.__call__ = None
b.__call__ = None

def positional(obj):
    return obj(3)

def keyword(obj):
    return obj(y=4)

def expanded(obj):
    return obj(*(3,), **{"y": 4})

assert a() == 13
assert (positional(a), keyword(a), expanded(a)) == (15, 15, 17)
assert (positional(b), keyword(b), expanded(b)) == (25, 25, 27)

def replacement(self, x=1, *, y=2):
    return self.tag * 10 + x + y

def unchanged():
    return 3

def mutate():
    Base.__call__ = replacement
    return 3

def with_argument(obj, argument):
    return obj(argument())

assert with_argument(a, unchanged) == 15
assert with_argument(a, mutate) == 105
assert (positional(b), keyword(b), expanded(b)) == (205, 205, 207)

class Holder: pass
holder = Holder()
holder.value = a
assert holder.value(3) == 105
assert holder.value(y=4) == 105
assert holder.value(*(3,), **{"y": 4}) == 107

try:
    a(self=a)
except TypeError:
    pass
else:
    assert False

class Blocked(Base):
    __call__ = None

try:
    Blocked()()
except TypeError:
    pass
else:
    assert False

del Base.__call__
assert (positional(b), keyword(b), expanded(b)) == (15, 15, 13)
del Fallback.__call__
for call in (positional, keyword, expanded):
    try:
        call(a)
    except TypeError:
        pass
    else:
        assert False

class Variadic:
    def __call__(*args, **kwargs):
        return args, kwargs

v = Variadic()
assert v() == ((v,), {})
assert v(1, 2) == ((v, 1, 2), {})
assert v(x=2) == ((v,), {"x": 2})
assert v(*(1, 2), **{"x": 3}) == ((v, 1, 2), {"x": 3})
)");
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, instance_expanded_call_reenters_during_keyword_preparation)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
def invoke(obj, kwargs):
    return obj(**kwargs)

class Outer:
    def __call__(self, *, key):
        return self.marker + key

class Inner:
    def __call__(self, *, key):
        return key * 2

inner = Inner()

def replacement(self, *, key):
    return -key

events = []
class Keyword(str):
    def __eq__(self, other): raise AssertionError("keyword equality hook")

key = Keyword("key")
class Mapping:
    def keys(self): return [key]
    def __getitem__(self, original):
        assert original is key
        events.append(original)
        assert invoke(inner, {"key": 5}) == 10
        Outer.__call__ = replacement
        return 4

outer = Outer()
outer.marker = 100
assert invoke(outer, {"key": 2}) == 102
assert invoke(outer, Mapping()) == -4
assert len(events) == 1
assert invoke(outer, {"key": 3}) == -3
assert invoke(inner, {"key": 6}) == 12
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, expanded_call_reentry_keeps_entry_function_rooted)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    CodeObject *program = context.compile_file(LR"(
class Target:
    def run(self, first, *rest, **kwargs):
        scratch = bytearray(128 * 1024)
        return first + rest[0] + kwargs["extra"]

def invoke(target, mapping):
    return target.run(*(10, 20), **mapping)

class Mapping:
    def keys(self): return ["extra"]
    def __getitem__(self, key):
        return invoke(Target(), {"extra": 2})

invoke(Target(), Mapping())
)");
    ASSERT_NE(nullptr, program);
    struct Observation
    {
        CodeObject *program;
        size_t collections = 0;
    } observation{program};
    context.vm().set_allocation_budget_for_testing(DefaultSlabSize);
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *,
           uint32_t, const PublishedFrameState &) {
            auto &state = *static_cast<Observation *>(opaque);
            if(!thread->get_machine()->safepoint_requests().requested(
                   SafepointAction::AllocationPressure))
                return;
            ++state.collections;
            bool saw_entry = false;
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                HeapObject *object = slot.load_pointer();
                if(object &&
                   object->native_layout_id() == NativeLayoutId::Function &&
                   static_cast<Function *>(object)->code_object.extract() ==
                       state.program)
                    saw_entry = true;
            });
            EXPECT_TRUE(saw_entry);
        },
        &observation);
    Value result = thread.run_clovervm_code_object(program);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_GE(observation.collections, 2u);
    EXPECT_EQ(Value::from_smi(62), result);
}

TEST(Interpreter, positional_call_preserves_live_register_after_unaligned_args)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<> target(thread, context.run_file(LR"(
def target(a, b):
    scaled = a * 10
    return scaled + b
target
)"));
    ASSERT_TRUE(has_native_layout<Function>(target.value()));

    CodeObjectBuilder builder(&context.vm(), nullptr,
                              context.vm().global_builtins_module(),
                              thread->make_internal_raw<Scope>(thread, nullptr),
                              interned_string(thread, L"<positional-caller>"));
    builder.configure_positional_function(1);
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 4);
        RegisterIndex callable = regs[0];
        RegisterIndex first_arg = regs[1];
        RegisterIndex survivor = regs[3];
        builder.emit_mov(0, callable, parameter_register(0)).value();
        builder.emit_mov_smi(0, first_arg, 10).value();
        builder.emit_mov_smi(0, regs[2], 20).value();
        builder.emit_mov_smi(0, survivor, 42).value();
        builder.emit_call_positional(0, callable, first_arg, 2).value();
        // Reuse the last argument slot to return (result, survivor).
        builder.emit_star(0, regs[2]).value();
        builder.emit_create_tuple(0, regs[2], 2).value();
        builder.emit_return(0).value();
    }
    TValue<Function> caller =
        builder.finalize_immortal_function(&context.vm()).value();
    for(int i = 0; i < 2; ++i)
    {
        Value result = thread->call_clovervm_function(caller, target.value());
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *tuple = native_cast<Tuple>(result);
        ASSERT_EQ(2u, tuple->size());
        EXPECT_EQ(Value::from_smi(120), tuple->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(42), tuple->item_unchecked(1));
    }
}

TEST(Interpreter, call_non_callable)
{
    expect_python_error(L"1()\n", L"TypeError", L"object is not callable");
}

TEST(Interpreter, call_non_callable_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    1()\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"TypeError", L"object is not callable");
}

static TValue<Function> make_native_test_thunk(VirtualMachine *vm,
                                               TValue<Function> original,
                                               Bytecode opcode, uint32_t index)
{
    CodeObject *source = original.extract()->code_object.extract();
    CodeObjectBuilder builder(
        vm, nullptr, vm->global_builtins_module(), nullptr,
        vm->get_or_create_interned_string_value(L"<native test>"));
    builder.function_signature() = source->function_signature;
    for(uint32_t i = 0; i < index; ++i)
        builder.add_native_function_target({}).value();
    uint32_t target =
        builder
            .add_native_function_target(source->native_function_targets.at(0))
            .value();
    EXPECT_EQ(index, target);
    uint32_t pc;
    if(opcode >= Bytecode::CallExtension0 && opcode <= Bytecode::CallExtension7)
    {
        CodeObjectBuilder::TemporaryReg handles(
            builder, native_handle_detail::frame_handle_cell_count);
        pc = builder.emit_call_extension(0, opcode, target).value();
    }
    else
        pc = builder.emit_call_intrinsic(0, opcode, target).value();
    builder.emit_return_or_raise_exception(0).value();
    TValue<Function> function = builder.finalize_immortal_function(vm).value();
    BytecodeInstruction call =
        decode_instruction(*function.extract()->code_object.extract(), pc);
    EXPECT_EQ(index, call.operands()[0].value);
    return function;
}

template <typename... Args>
static Value native_digits(ThreadState *thread, Args... args)
{
    EXPECT_NE(nullptr, innermost_interpreted_frame());
    int64_t result = 0;
    ((result = result * 10 + args.get_smi()), ...);
    return Value::from_smi(result);
}

template <typename... Args>
static clover_handle extension_digits(clover_context *ctx, Args... args)
{
    return allocate_handle(ctx,
                           native_digits(ctx->thread, resolve_handle(args)...));
}

TEST(Interpreter, native_target_slots_preserve_argument_order)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    TValue<String> name = interned_string(thread, L"digits");
    auto check = [&](auto intrinsic, auto extension, int expected,
                     auto... args) {
        SCOPED_TRACE(sizeof...(args));
        TValue<Function> native =
            make_intrinsic_function(&context.vm(), intrinsic).value();
        TValue<Function> ext =
            make_extension_function(&context.vm(), name, extension,
                                    Optional<TValue<String>>::none())
                .value();
        for(TValue<Function> function: {native, ext})
        {
            CodeObject *code = function.extract()->code_object.extract();
            EXPECT_TRUE(code->code.empty());
            EXPECT_TRUE(code->source_offsets.empty());
            EXPECT_EQ(0u, code->n_temporaries);
        }
        static constexpr InterpreterEntry entries[]{
#define CL_NATIVE_ADAPTER_ARITY(n) cl_interpreter_to_extension##n,
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
        };
        EXPECT_EQ(entries[sizeof...(args)],
                  ext.extract()->code_object.extract()->interpreter_call_entry);
        EXPECT_EQ(
            Value::from_smi(expected),
            thread->call_clovervm_function(ext, Value::from_smi(args)...));
        auto check_slots = [&](TValue<Function> original, Bytecode first) {
            const Bytecode opcode = Bytecode(uint32_t(first) + sizeof...(args));
            for(uint32_t index: {0u, 1u})
            {
                SCOPED_TRACE(index);
                TValue<Function> function = make_native_test_thunk(
                    &context.vm(), original, opcode, index);
                EXPECT_EQ(Value::from_smi(expected),
                          thread->call_clovervm_function(
                              function, Value::from_smi(args)...));
            }
        };
        check_slots(native, Bytecode::CallIntrinsic0);
        check_slots(ext, Bytecode::CallExtension0);
    };
    check(static_cast<IntrinsicFunction0>(native_digits),
          static_cast<clover_extension_fn_0>(extension_digits), 0);
    check(static_cast<IntrinsicFunction1>(native_digits),
          static_cast<clover_extension_fn_1>(extension_digits), 1, 1);
    check(static_cast<IntrinsicFunction2>(native_digits),
          static_cast<clover_extension_fn_2>(extension_digits), 12, 1, 2);
    check(static_cast<IntrinsicFunction3>(native_digits),
          static_cast<clover_extension_fn_3>(extension_digits), 123, 1, 2, 3);
    check(static_cast<IntrinsicFunction4>(native_digits),
          static_cast<clover_extension_fn_4>(extension_digits), 1234, 1, 2, 3,
          4);
    check(static_cast<IntrinsicFunction5>(native_digits),
          static_cast<clover_extension_fn_5>(extension_digits), 12345, 1, 2, 3,
          4, 5);
    check(static_cast<IntrinsicFunction6>(native_digits),
          static_cast<clover_extension_fn_6>(extension_digits), 123456, 1, 2, 3,
          4, 5, 6);
    check(static_cast<IntrinsicFunction7>(native_digits),
          static_cast<clover_extension_fn_7>(extension_digits), 1234567, 1, 2,
          3, 4, 5, 6, 7);
}

// On System V x86-64 the sixth and seventh handles travel on the stack.
template <typename... Tail>
static clover_handle
extension_reenter_wide(clover_context *ctx, clover_handle callback,
                       clover_handle, clover_handle, clover_handle,
                       clover_handle, clover_handle sixth, Tail... tail)
{
    const clover_handle args[]{sixth, tail...};
    const clover_handle last = args[sizeof...(tail)];
    clover_handle local = allocate_handle(ctx, resolve_handle(sixth));
    while(!ctx->current_chunk)
        allocate_handle(ctx, Value::None());
    clover_handle overflow = allocate_handle(ctx, resolve_handle(last));

    Value result = ctx->thread->call_clovervm_function(
        TValue<Function>::from_value_assumed(resolve_handle(callback)));
    if(result.is_exception_marker())
        return allocate_handle(ctx, result);
    EXPECT_EQ(resolve_handle(sixth), resolve_handle(local));
    EXPECT_EQ(resolve_handle(last), resolve_handle(overflow));
    return last;
}

TEST(Interpreter, extension_stack_handles_survive_reentry_and_unwinding)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope active(thread);
    CodeObject *code = context.compile_file(LR"(
import gc
error = ValueError("wide extension")
def collect():
    gc.collect()
def fail():
    gc.collect()
    raise error
def run():
    a = []
    assert six(collect, 2, 3, 4, 5, a) is a
    a = []
    b = []
    assert seven(collect, 2, 3, 4, 5, a, b) is b
    try:
        six(fail, 2, 3, 4, 5, a)
    except ValueError as caught:
        assert caught is error
    else:
        return False
    try:
        seven(fail, 2, 3, 4, 5, a, b)
    except ValueError as caught:
        return caught is error
    return False
run()
)");
    auto bind = [&](const wchar_t *name, auto target) {
        store_global_to_module_for_test(
            context, code, name,
            make_extension_function(&context.vm(),
                                    interned_string(thread, name), target,
                                    Optional<TValue<String>>::none()));
    };
    bind(L"six", extension_reenter_wide<>);
    bind(L"seven", extension_reenter_wide<clover_handle>);
    EXPECT_EQ(Value::True(), thread->run_clovervm_code_object(code));
    EXPECT_FALSE(thread->has_pending_exception());
}

TEST(Interpreter, native_functions_retain_their_code_only_while_reachable)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope active(thread);
    auto check = [&](TValue<Function> fn) {
        ASSERT_TRUE(fn.raw_value().is_collectible_ptr());
        ASSERT_TRUE(
            fn.extract()->code_object.value().raw_value().is_collectible_ptr());
        CodeObject *code = fn.extract()->code_object.extract();
        Function *unrooted;
        {
            StackRoot<TValue<Function>> root(thread, fn);
            const int64_t before = root.raw_value().as.integer;
            ASSERT_TRUE(context.collect_at_safepoint());
            EXPECT_NE(before, root.raw_value().as.integer);
            EXPECT_EQ(code, root.extract()->code_object.extract());
            // Calling it here would also root it in the entry adapter's call
            // IC.
            unrooted = root.extract();
        }
        ASSERT_TRUE(context.collect_at_safepoint(
            [&](const gc::CloverHeapAdapter &marks) {
                EXPECT_EQ(nullptr, test::trace_survivor(marks, unrooted));
                EXPECT_FALSE(marks.is_marked(code));
            }));
    };
    check(make_intrinsic_function(&context.vm(), native_zero).value());
    check(make_extension_function(
              &context.vm(), interned_string(thread, L"answer"),
              +[](clover_context *ctx) {
                  return allocate_handle(ctx, Value::from_smi(17));
              },
              Optional<TValue<String>>::none())
              .value());
}

TEST(Interpreter, native_target_capacity_survives_builder_move)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    CodeObjectBuilder builder(&context.vm(), nullptr,
                              context.vm().global_builtins_module(), nullptr,
                              interned_string(thread, L"targets"));
    EXPECT_EQ(
        0u,
        builder.add_native_function_target({.fixed0 = native_zero}).value());
    CodeObjectBuilder moved(std::move(builder));
    EXPECT_EQ(1u, moved
                      .add_native_function_target(
                          {.fixed0 = native_stop_iteration_with_value})
                      .value());
    EXPECT_FALSE(
        moved.add_native_function_target({.fixed0 = native_zero}).has_value());
    expect_thread_python_error(
        thread, L"SystemError",
        L"native function target table index out of range");
    thread->clear_pending_exception();
    moved.emit_call_intrinsic(0, Bytecode::CallIntrinsic0, 1).value();
    moved.emit_return_or_raise_exception(0).value();
    TValue<Function> native =
        moved.finalize_immortal_function(&context.vm()).value();
    ASSERT_TRUE(thread->call_clovervm_function(native).is_exception_marker());
    EXPECT_EQ(L"StopIteration: 123", format_pending_python_exception(thread));
    thread->clear_pending_exception();
}

TEST(Interpreter, call_intrinsic_zero_arg_function)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"native_zero()\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_zero",
        make_intrinsic_function(&test_context.vm(), native_zero));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(17), actual);
}

TEST(Interpreter, call_intrinsic_seven_arg_function)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj =
        test_context.compile_file(L"native_sum7(1, 2, 3, 4, 5, 6, 7)\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_sum7",
        make_intrinsic_function(&test_context.vm(), native_sum7));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(28), actual);
}

TEST(Interpreter, every_safepoint_reclamation_reclaims_unrooted_object)
{
    g_every_safepoint_reclamation_target_address = nullptr;

    test::VmTestContext test_context;
    ThreadState *thread = test_context.thread();
    ThreadState::ActivationScope activation_scope(thread);
    CodeObject *code_obj =
        test_context.compile_file(L"def exercise():\n"
                                  L"    x = make_large_tuple()\n"
                                  L"    capture_target(x)\n"
                                  L"    x = 1\n"
                                  L"    reclamation_ping()\n"
                                  L"exercise()\n");
    store_global_to_module_for_test(
        test_context, code_obj, L"make_large_tuple",
        make_intrinsic_function(
            &test_context.vm(),
            native_large_tuple_for_every_safepoint_reclamation));
    store_global_to_module_for_test(
        test_context, code_obj, L"capture_target",
        make_intrinsic_function(
            &test_context.vm(),
            native_capture_every_safepoint_reclamation_target));
    store_global_to_module_for_test(
        test_context, code_obj, L"reclamation_ping",
        make_intrinsic_function(&test_context.vm(),
                                native_every_safepoint_reclamation_ping));
    SlabPool &heap = test_context.vm().get_slab_pool();
    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    Value result = thread->run_clovervm_code_object(code_obj);

    ASSERT_FALSE(result.is_exception_marker());
    ASSERT_NE(nullptr, g_every_safepoint_reclamation_target_address);
    EXPECT_FALSE(heap.contains_active_address_for_testing(
        g_every_safepoint_reclamation_target_address));
}

TEST(Interpreter, dict_literal_clears_accumulator_on_hash_failure)
{
    test::VmTestContext context;
    // A bare handler at the end of a file returns the incoming accumulator.
    Value result = context.run_file(LR"(
class Key:
    def __hash__(self):
        raise ValueError
try:
    d = {Key(): float("1.5")}
except:
    pass
)");
    EXPECT_FALSE(context.thread()->has_pending_exception());
    EXPECT_EQ(Value::None(), result);
}

TEST(Interpreter, dict_literal_survives_allocation_pressure_in_hash)
{
    test::VmTestContext context;
    context.vm().set_allocation_budget_for_testing(DefaultSlabSize);
    // The first hash collects before the literal publishes its dictionary.
    // The second collects with the completed dictionary in the caller.
    EXPECT_EQ(Value::from_smi(42), context.run_file(LR"(
class Key:
    def __hash__(self):
        scratch = bytearray(128 * 1024)
        return 7

key = Key()
d = {key: 42}
d[key]
)"));
}

static void check_dict_literal_retains_builder_across_reclamation_callbacks(
    test::ReclamationMode mode)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    // Self-checking callback order and failure semantics also match CPython
    // 3.14.5. Reclamation exercises the unpublished literal's native owner.
    const auto source = test::reclamation_source(mode, LR"PY(
events = []
fail_hash = False
fail_equal = False
expected = ValueError("callback failure")
class Key:
    def __init__(self, name):
        self.name = name
    def __hash__(self):
        events.append("hash " + self.name)
        if focused_collection: gc.collect()
        garbage = []
        for i in range(12):
            garbage.append([i])
        if fail_hash and self.name == "b":
            raise expected
        return 37
    def __eq__(self, other):
        events.append("eq " + self.name + " " + other.name)
        if focused_collection: gc.collect()
        garbage = []
        for i in range(12):
            garbage.append([i])
        if fail_equal:
            raise expected
        return self.name == other.name
first = Key("a")
second = Key("b")
result = {first: [1], second: [2]}
assert events == ["hash a", "hash b", "eq a b"]
assert len(result) == 2
assert result[first] == [1] and result[second] == [2]
for mode in ("hash", "equal"):
    fail_hash = mode == "hash"
    fail_equal = mode == "equal"
    result = "unchanged"
    try:
        result = {first: [3], second: [4]}
    except ValueError as caught:
        assert caught is expected
    else:
        raise AssertionError("expected callback failure")
    assert result == "unchanged"
fail_hash = False
fail_equal = False
result = {first: [5], second: [6]}
assert len(result) == 2
assert result[first] == [5] and result[second] == [6]
)PY");
    CodeObject *code = context.compile_file(source.c_str());
    if(mode == test::ReclamationMode::EverySafepoint)
        context.vm().start_forcing_safepoints(
            SafepointAction::ExplicitFullCollection);
    const auto before = context.vm().collection_statistics().full.count;
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
    if(mode == test::ReclamationMode::Regular)
    {
        EXPECT_GE(context.vm().collection_statistics().full.count - before, 3u);
    }
}

TEST(Interpreter, dict_literal_retains_builder_across_reclamation_callbacks)
{
    check_dict_literal_retains_builder_across_reclamation_callbacks(
        test::ReclamationMode::Regular);
}

TEST(HeavyInterpreter,
     dict_literal_retains_builder_across_reclamation_callbacks)
{
    check_dict_literal_retains_builder_across_reclamation_callbacks(
        test::ReclamationMode::EverySafepoint);
}

TEST(Interpreter, native_entry_links_survive_nested_reentry)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());

    CodeObject *code_obj = test_context.compile_file(
        L"def inner(held):\n"
        L"    return native_inner()\n"
        L"def outer():\n"
        L"    return native_outer(1, 2, 3, 4, 5, [], inner)\n"
        L"outer()\n");
    store_global_to_module_for_test(
        test_context, code_obj, L"native_inner",
        make_intrinsic_function(&test_context.vm(), native_weave_inner));
    auto outer =
        make_intrinsic_function(&test_context.vm(), native_weave_outer).value();
    store_global_to_module_for_test(test_context, code_obj, L"native_outer",
                                    outer);

    struct Observation
    {
        TValue<String> inner_name;
        Value *outer_fp = nullptr;
        int visits = 0;
    } observed{test_context.vm().get_or_create_interned_string_value(L"inner")};
    test_context.vm().set_safepoint_callback_for_testing(
        [](void *context, ThreadState *thread, Value, Value *fp,
           CodeObject *code, uint32_t offset,
           const PublishedFrameState &record) {
            auto &observation = *static_cast<Observation *>(context);
            if(code->name.value() != observation.inner_name ||
               offset != bytecode_length(Bytecode::Enter))
            {
                return;
            }
            Value *adapter_fp = decode_frame_payload_ptr<Value *>(
                fp[FrameHeaderPreviousFpOffset]);
            EXPECT_EQ(fp, record.frame_pointer);
            EXPECT_EQ(Value::from_oop(code),
                      record.active_code_object_or_not_present);
            Value *outer_fp = nullptr;
            NativeStackWalk::from_native_safepoint().visit_frames(
                [&](Value *frame, const char *site, const Value *,
                    const Value *) {
                    if(site == &cl_resume_interpreter_from_intrinsic7)
                        outer_fp = frame;
                });
            ASSERT_NE(nullptr, outer_fp);
            EXPECT_GT(outer_fp, adapter_fp);
            EXPECT_TRUE(has_native_layout<List>(fp[parameter_register(0)]));
            if(observation.visits++ == 0)
            {
                observation.outer_fp = outer_fp;
            }
            EXPECT_EQ(observation.outer_fp, outer_fp);
        },
        &observed);
    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);

    test_context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(Value::from_smi(42), actual);
    EXPECT_EQ(2, observed.visits);
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
}

template <typename... Args>
static Value adapter_stop_iteration(ThreadState *thread, Args...)
{
    return thread->set_pending_stop_iteration_value(Value::from_smi(123));
}

TEST(Interpreter, intrinsic_adapters_preserve_argument_order_and_propagate)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope active(thread);
    auto check = [&](InterpreterEntry entry, int expected, auto... args) {
        SCOPED_TRACE(sizeof...(args));
        auto invoke = [&](auto target) {
            TValue<Function> function =
                make_intrinsic_function(&context.vm(), target).value();
            CodeObject *code = function.extract()->code_object.extract();
            EXPECT_EQ(entry, code->interpreter_call_entry);
            return thread->call_clovervm_function(function, args...);
        };
        EXPECT_EQ(Value::from_smi(expected),
                  invoke(native_digits<decltype(args)...>));
        ASSERT_TRUE(invoke(adapter_stop_iteration<decltype(args)...>)
                        .is_exception_marker());
        EXPECT_EQ(L"StopIteration: 123",
                  format_pending_python_exception(thread));
        thread->clear_pending_exception();
    };

    const auto d = Value::from_smi;
    check(cl_interpreter_to_intrinsic0, 0);
    check(cl_interpreter_to_intrinsic1, 1, d(1));
    check(cl_interpreter_to_intrinsic2, 12, d(1), d(2));
    check(cl_interpreter_to_intrinsic3, 123, d(1), d(2), d(3));
    check(cl_interpreter_to_intrinsic4, 1234, d(1), d(2), d(3), d(4));
    check(cl_interpreter_to_intrinsic5, 12345, d(1), d(2), d(3), d(4), d(5));
    check(cl_interpreter_to_intrinsic6, 123456, d(1), d(2), d(3), d(4), d(5),
          d(6));
    check(cl_interpreter_to_intrinsic7, 1234567, d(1), d(2), d(3), d(4), d(5),
          d(6), d(7));
}

TEST(Interpreter, intrinsic_adapter_returns_or_unwinds_to_interpreted_caller)
{
    test::VmTestContext context;
    ThreadState::ActivationScope active(context.thread());
    CodeObject *code = context.compile_file(LR"(
assert native_call(42) == 42
try:
    native_call(None)
except SystemError as error:
    assert str(error) == "exception marker without pending exception"
    caught = True
caught
)");
    auto function = make_intrinsic_function(
        &context.vm(), +[](ThreadState *, Value argument) {
            return argument == Value::None() ? Value::exception_marker()
                                             : argument;
        });
    ASSERT_TRUE(function.has_value());
    store_global_to_module_for_test(context, code, L"native_call",
                                    function.value());
    EXPECT_EQ(Value::True(), context.thread()->run_clovervm_code_object(code));
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

static Value native_call_and_cleanup(ThreadState *thread, Value callback)
{
    EXPECT_EQ(1u, thread->managed_entry_depth());
    StackRoot<TValue<Function>> function(
        thread, TValue<Function>::from_value_assumed(callback));
    StackRoot<TValue<List>> token(thread, thread->make_object_value<List>());
    const auto before =
        thread->get_machine()->collection_statistics().full.count;
    Value result =
        thread->call_clovervm_function(function.value(), token.raw_value());
    EXPECT_EQ(1u, thread->managed_entry_depth());
    EXPECT_GT(thread->get_machine()->collection_statistics().full.count,
              before);
    // Make native cleanup visible to Python even on the exception path.
    token.extract()->append(thread, Value::True());
    return result;
}

static void check_native_callback(const wchar_t *source)
{
    test::VmTestContext context;
    ThreadState::ActivationScope active(context.thread());
    CodeObject *code = context.compile_file(source);
    store_global_to_module_for_test(
        context, code, L"native_call",
        make_intrinsic_function(&context.vm(), native_call_and_cleanup));
    EXPECT_EQ(0u, context.thread()->managed_entry_depth());
    EXPECT_EQ(Value::True(), context.thread()->run_clovervm_code_object(code));
    EXPECT_EQ(0u, context.thread()->managed_entry_depth());
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

TEST(Interpreter, native_callback_preserves_suspended_callers_during_collection)
{
    check_native_callback(LR"(
import gc

def callback(token):
    gc.collect()
    return token

def inner(outer_value):
    saved = [outer_value]
    token = native_call(callback)
    assert token == [True]
    return saved

def outer():
    value = []
    saved = inner(value)
    assert saved[0] is value

outer()
True
)");
}

TEST(Interpreter, native_callback_cleans_up_before_python_unwinds_and_reenters)
{
    check_native_callback(LR"(
import gc
tokens = []
failure = ValueError("callback")

def fail(token):
    tokens.append(token)
    gc.collect()
    raise failure

def succeed(token):
    gc.collect()
    return token

def inner(outer_value):
    saved = [outer_value]
    try:
        native_call(fail)
    finally:
        assert tokens[0] == [True]
        tokens[0].append(saved[0])

def outer():
    value = []
    try:
        inner(value)
    except ValueError as caught:
        assert caught is failure
        assert tokens[0][1] is value
    else:
        raise AssertionError
    fresh = native_call(succeed)
    assert fresh is not tokens[0] and fresh == [True]

outer()
True
)");
}

TEST(Interpreter, return_exception_marker_to_native_restores_entry_depth)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_object =
        make_return_exception_marker_to_native_code(test_context);
    (void)test_context.thread()->set_pending_stop_iteration_no_value();

    Value actual = run_interpreter(Value::None(), nullptr, 0, code_object,
                                   test_context.thread());

    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_TRUE(test_context.thread()->has_pending_exception());
    EXPECT_EQ(PendingExceptionKind::StopIteration,
              test_context.thread()->pending_exception_kind());
    test_context.thread()->clear_pending_exception();
}

TEST(Interpreter, return_exception_marker_to_native_requires_pending_exception)
{
    test::VmTestContext test_context;
    ThreadState *thread = test_context.thread();
    ThreadState::ActivationScope activation_scope(thread);
    CodeObject *code_object =
        make_return_exception_marker_to_native_code(test_context);
    Value actual =
        run_interpreter(Value::None(), nullptr, 0, code_object, thread);
    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(0u, thread->managed_entry_depth());
    expect_thread_python_error(
        thread, L"SystemError",
        L"exception marker native return without pending exception");
}

TEST(Interpreter, clover_function_entry_adapter_bytecode_shape)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    CodeObject *adapter =
        test_context.vm()
            .clover_function_entry_adapter(test_context.thread(), 2)
            .value();

    std::string actual = fmt::to_string(*adapter);
    std::string expected = "Code object:\n"
                           "    0 Enter #4\n"
                           "    3 Mov r0, p0\n"
                           "    6 Mov r1, p1\n"
                           "    9 Mov r2, p2\n"
                           "   12 CallPositional r0, {r1..r2}, call_ic[0]\n"
                           "   17 ReturnToNative\n"
                           "   18 ReturnExceptionMarkerToNative\n"
                           "Exception table:\n"
                           "    12..17 -> 18\n";
    EXPECT_EQ(expected, actual);
}

TEST(Interpreter, clover_function_entry_adapter_calls_managed_function)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value function = make_test_function(test_context, L"f",
                                        L"def f(a, b):\n"
                                        L"    return a + b\n");
    CodeObject *adapter =
        test_context.vm()
            .clover_function_entry_adapter(test_context.thread(), 2)
            .value();
    Value args[] = {Value::from_smi(20), Value::from_smi(22)};
    Value actual =
        run_interpreter(function, args, 2, adapter, test_context.thread());
    EXPECT_EQ(Value::from_smi(42), actual);
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, clover_function_entry_adapter_returns_pending_exception)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value function = make_test_function(test_context, L"f",
                                        L"def f():\n"
                                        L"    raise ValueError\n");
    CodeObject *adapter =
        test_context.vm()
            .clover_function_entry_adapter(test_context.thread(), 0)
            .value();
    EXPECT_EQ(1u, adapter->n_temporaries);
    EXPECT_NE(std::string::npos,
              fmt::to_string(*adapter).find("CallPositional r0, {r0:0}"));
    Value actual =
        run_interpreter(function, nullptr, 0, adapter, test_context.thread());
    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_TRUE(test_context.thread()->has_pending_exception());
    EXPECT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    test_context.thread()->clear_pending_exception();
}

TEST(Interpreter, call_clovervm_function_overloads_call_managed_functions)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    Value zero = make_test_function(test_context, L"zero",
                                    L"def zero():\n"
                                    L"    return 7\n");
    EXPECT_EQ(Value::from_smi(7),
              test_context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(zero)));

    Value inc = make_test_function(test_context, L"inc",
                                   L"def inc(a):\n"
                                   L"    return a + 1\n");
    EXPECT_EQ(
        Value::from_smi(11),
        test_context.thread()->call_clovervm_function(
            TValue<Function>::from_value_assumed(inc), Value::from_smi(10)));

    Value add = make_test_function(test_context, L"add",
                                   L"def add(a, b):\n"
                                   L"    return a + b\n");
    EXPECT_EQ(Value::from_smi(30),
              test_context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(add),
                  Value::from_smi(10), Value::from_smi(20)));

    Value sum3 = make_test_function(test_context, L"sum3",
                                    L"def sum3(a, b, c):\n"
                                    L"    return a + b + c\n");
    EXPECT_EQ(Value::from_smi(60),
              test_context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(sum3),
                  Value::from_smi(10), Value::from_smi(20),
                  Value::from_smi(30)));

    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, call_clovervm_function_returns_pending_exception)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value function = make_test_function(test_context, L"f",
                                        L"def f(a):\n"
                                        L"    raise ValueError\n");

    Value actual = test_context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(function), Value::from_smi(10));

    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_TRUE(test_context.thread()->has_pending_exception());
    EXPECT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    test_context.thread()->clear_pending_exception();
}

TEST(Interpreter, call_clovervm_function_uses_function_call_adaptation)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value function = make_test_function(test_context, L"f",
                                        L"def f(a, b=32):\n"
                                        L"    return a + b\n");

    Value actual = test_context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(function), Value::from_smi(10));

    EXPECT_EQ(Value::from_smi(42), actual);
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, call_clovervm_method_binds_class_function_receiver)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value method = make_test_function(test_context, L"method",
                                      L"def method(self, value):\n"
                                      L"    return value + 5\n");
    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"MethodSource"));
    TValue<String> method_name(
        test_context.vm().get_or_create_interned_string_value(L"method"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    StackRoot<TValue<Instance>> instance(
        test_context.thread(),
        test_context.thread()->make_internal_value<Instance>(cls));
    ASSERT_TRUE(
        cls->set_own_property(test_context.thread(), method_name, method)
            .value());

    Value actual = test_context.thread()->call_clovervm_method(
        instance.raw_value(), method_name, Value::from_smi(37));

    EXPECT_EQ(Value::from_smi(42), actual);
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, call_clovervm_method_calls_unbound_own_function)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value method = make_test_function(test_context, L"method",
                                      L"def method():\n"
                                      L"    return 42\n");
    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"MethodSource"));
    TValue<String> method_name(
        test_context.vm().get_or_create_interned_string_value(L"method"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    StackRoot<TValue<Instance>> instance(
        test_context.thread(),
        test_context.thread()->make_internal_value<Instance>(cls));
    ASSERT_TRUE(
        instance.extract()
            ->set_own_property(test_context.thread(), method_name, method)
            .value());

    Value actual = test_context.thread()->call_clovervm_method(
        instance.raw_value(), method_name);

    EXPECT_EQ(Value::from_smi(42), actual);
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, call_clovervm_method_uses_function_call_adaptation)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value method = make_test_function(test_context, L"method",
                                      L"def method(self, value=32):\n"
                                      L"    return value + 10\n");
    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"MethodSource"));
    TValue<String> method_name(
        test_context.vm().get_or_create_interned_string_value(L"method"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    StackRoot<TValue<Instance>> instance(
        test_context.thread(),
        test_context.thread()->make_internal_value<Instance>(cls));
    ASSERT_TRUE(
        cls->set_own_property(test_context.thread(), method_name, method)
            .value());

    Value actual = test_context.thread()->call_clovervm_method(
        instance.raw_value(), method_name);

    EXPECT_EQ(Value::from_smi(42), actual);
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, value_repr_uses_special_method_lookup)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    StackRoot<TValue<Function>> class_repr(
        test_context.thread(),
        TValue<Function>::from_value_assumed(
            make_test_function(test_context, L"class_repr",
                               L"def class_repr(self):\n"
                               L"    return 'class repr'\n")));
    Value instance_repr = make_test_function(test_context, L"instance_repr",
                                             L"def instance_repr():\n"
                                             L"    return 'instance repr'\n");
    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"ReprSource"));
    TValue<String> dunder_repr_name(
        test_context.vm().get_or_create_interned_string_value(L"__repr__"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    StackRoot<TValue<Instance>> instance(
        test_context.thread(),
        test_context.thread()->make_internal_value<Instance>(cls));
    ASSERT_TRUE(cls->set_own_property(test_context.thread(), dunder_repr_name,
                                      class_repr.raw_value())
                    .value());
    ASSERT_TRUE(instance.extract()
                    ->set_own_property(test_context.thread(), dunder_repr_name,
                                       instance_repr)
                    .value());

    Value actual =
        value_to_repr_string(test_context.thread(), instance.raw_value());

    ASSERT_FALSE(actual.is_exception_marker());
    ASSERT_TRUE(has_native_layout<String>(actual));
    EXPECT_STREQ(L"class repr",
                 string_as_wchar_t(TValue<String>::from_value_assumed(actual)));
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, call_clovervm_method_calls_inline_value_native_methods)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<String> dunder_str_name(
        test_context.vm().get_or_create_interned_string_value(L"__str__"));
    TValue<String> dunder_repr_name(
        test_context.vm().get_or_create_interned_string_value(L"__repr__"));

    auto expect_method_string = [&](Value receiver, TValue<String> name,
                                    const wchar_t *expected) {
        Value actual =
            test_context.thread()->call_clovervm_method(receiver, name);

        ASSERT_FALSE(actual.is_exception_marker());
        ASSERT_TRUE(has_native_layout<String>(actual));
        EXPECT_STREQ(expected, string_as_wchar_t(
                                   TValue<String>::from_value_assumed(actual)));
        EXPECT_FALSE(test_context.thread()->has_pending_exception());
    };

    expect_method_string(Value::from_smi(42), dunder_str_name, L"42");
    expect_method_string(Value::from_smi(-7), dunder_repr_name, L"-7");
    expect_method_string(Value::True(), dunder_str_name, L"True");
    expect_method_string(Value::False(), dunder_repr_name, L"False");
    expect_method_string(Value::None(), dunder_str_name, L"None");
    expect_method_string(Value::None(), dunder_repr_name, L"None");
    expect_method_string(Value::NotImplemented(), dunder_str_name,
                         L"NotImplemented");
    expect_method_string(Value::NotImplemented(), dunder_repr_name,
                         L"NotImplemented");
    expect_method_string(Value::Ellipsis(), dunder_str_name, L"Ellipsis");
    expect_method_string(Value::Ellipsis(), dunder_repr_name, L"Ellipsis");
}

TEST(Interpreter, builtin_singletons_have_names_types_and_truthiness)
{
    test::VmTestContext test_context;

    EXPECT_EQ(Value::NotImplemented(),
              test_context.run_file(L"NotImplemented\n"));
    EXPECT_EQ(Value::Ellipsis(), test_context.run_file(L"Ellipsis\n"));
    EXPECT_EQ(Value::Ellipsis(), test_context.run_file(L"...\n"));

    EXPECT_STREQ(
        L"NotImplementedType",
        string_as_wchar_t(
            test_context.vm().not_implemented_type_class()->get_name()));
    EXPECT_STREQ(
        L"ellipsis",
        string_as_wchar_t(test_context.vm().ellipsis_type_class()->get_name()));

    EXPECT_EQ(Value::from_smi(1), test_context.run_file(L"if NotImplemented:\n"
                                                        L"    x = 1\n"
                                                        L"else:\n"
                                                        L"    x = 0\n"
                                                        L"x\n"));
    EXPECT_EQ(Value::from_smi(1), test_context.run_file(L"if Ellipsis:\n"
                                                        L"    x = 1\n"
                                                        L"else:\n"
                                                        L"    x = 0\n"
                                                        L"x\n"));
}

TEST(Interpreter, call_clovervm_method_calls_builtin_repr_methods)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    TValue<String> dunder_str_name(
        test_context.vm().get_or_create_interned_string_value(L"__str__"));
    TValue<String> dunder_repr_name(
        test_context.vm().get_or_create_interned_string_value(L"__repr__"));

    auto expect_method_string = [&](Value receiver, TValue<String> name,
                                    const wchar_t *expected) {
        Value actual =
            test_context.thread()->call_clovervm_method(receiver, name);

        ASSERT_FALSE(actual.is_exception_marker());
        ASSERT_TRUE(has_native_layout<String>(actual));
        EXPECT_STREQ(expected, string_as_wchar_t(
                                   TValue<String>::from_value_assumed(actual)));
        EXPECT_FALSE(test_context.thread()->has_pending_exception());
    };

    TValue<String> string =
        test_context.vm().get_or_create_interned_string_value(L"a'b\n");
    expect_method_string(string.raw_value(), dunder_repr_name, L"'a\\'b\\n'");

    StackRoot<TValue<List>> list(
        test_context.thread(),
        test_context.thread()->make_object_value<List>());
    list.extract()->append(test_context.thread(), Value::from_smi(42));
    list.extract()->append(test_context.thread(), Value::True());
    list.extract()->append(test_context.thread(), Value::None());
    list.extract()->append(test_context.thread(), string.raw_value());
    expect_method_string(list.raw_value(), dunder_repr_name,
                         L"[42, True, None, 'a\\'b\\n']");
    expect_method_string(list.raw_value(), dunder_str_name,
                         L"[42, True, None, 'a\\'b\\n']");

    Tuple *empty_tuple = test_context.thread()->make_object_raw<Tuple>(0);
    expect_method_string(Value::from_oop(empty_tuple), dunder_repr_name, L"()");

    Tuple *singleton_tuple = test_context.thread()->make_object_raw<Tuple>(1);
    singleton_tuple->initialize_item_unchecked(test_context.thread(), 0,
                                               Value::from_smi(42));
    expect_method_string(Value::from_oop(singleton_tuple), dunder_repr_name,
                         L"(42,)");

    Tuple *tuple = test_context.thread()->make_object_raw<Tuple>(2);
    tuple->initialize_item_unchecked(test_context.thread(), 0,
                                     Value::from_smi(42));
    tuple->initialize_item_unchecked(test_context.thread(), 1,
                                     string.raw_value());
    expect_method_string(Value::from_oop(tuple), dunder_str_name,
                         L"(42, 'a\\'b\\n')");

    StackRoot<TValue<Dict>> dict_owner(
        test_context.thread(),
        test_context.thread()->make_object_value<Dict>(test_context.thread()));
    Dict *dict = dict_owner.extract();
    TValue<String> alpha =
        test_context.vm().get_or_create_interned_string_value(L"alpha");
    TValue<String> beta =
        test_context.vm().get_or_create_interned_string_value(L"beta");
    TValue<String> removed =
        test_context.vm().get_or_create_interned_string_value(L"removed");
    ASSERT_FALSE(
        dict->set_item_for_str(test_context.thread(), alpha, Value::from_smi(1))
            .has_exception());
    ASSERT_FALSE(dict->set_item_for_str(test_context.thread(), removed,
                                        Value::from_smi(99))
                     .has_exception());
    ASSERT_FALSE(
        dict->set_item_for_str(test_context.thread(), beta, Value::True())
            .has_exception());
    ASSERT_FALSE(
        dict->del_item_for_str(test_context.thread(), removed).has_exception());
    expect_method_string(dict_owner.raw_value(), dunder_repr_name,
                         L"{'alpha': 1, 'beta': True}");
    expect_method_string(dict_owner.raw_value(), dunder_str_name,
                         L"{'alpha': 1, 'beta': True}");

    Dict *reordered_dict =
        test_context.thread()->make_object_raw<Dict>(test_context.thread());
    ASSERT_FALSE(
        reordered_dict
            ->set_item_for_str(test_context.thread(), beta, Value::True())
            .has_exception());
    ASSERT_FALSE(
        reordered_dict
            ->set_item_for_str(test_context.thread(), alpha, Value::from_smi(1))
            .has_exception());
    expect_method_string(Value::from_oop(reordered_dict), dunder_str_name,
                         L"{'beta': True, 'alpha': 1}");

    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"Plain"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    StackRoot<TValue<Instance>> instance(
        test_context.thread(),
        test_context.thread()->make_internal_value<Instance>(cls));
    expect_method_string(instance.raw_value(), dunder_repr_name,
                         L"<Plain object>");
    expect_method_string(instance.raw_value(), dunder_str_name,
                         L"<Plain object>");
}

TEST(Interpreter, call_clovervm_method_reports_missing_method)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"MethodSource"));
    TValue<String> method_name(
        test_context.vm().get_or_create_interned_string_value(L"method"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *instance =
        test_context.thread()->make_internal_raw<Instance>(cls);

    Value actual = test_context.thread()->call_clovervm_method(
        Value::from_oop(instance), method_name);

    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    expect_thread_python_error(test_context.thread(), L"AttributeError", L"");
    test_context.thread()->clear_pending_exception();
}

TEST(Interpreter, call_clovervm_method_reports_non_callable_method)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"MethodSource"));
    TValue<String> method_name(
        test_context.vm().get_or_create_interned_string_value(L"method"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *instance =
        test_context.thread()->make_internal_raw<Instance>(cls);
    ASSERT_TRUE(cls->set_own_property(test_context.thread(), method_name,
                                      Value::from_smi(7))
                    .value());

    Value actual = test_context.thread()->call_clovervm_method(
        Value::from_oop(instance), method_name);

    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(0u, test_context.thread()->managed_entry_depth());
    EXPECT_EQ(nullptr, test_context.thread()->published_walk());
    expect_thread_python_error(test_context.thread(), L"TypeError",
                               L"object is not callable");
    test_context.thread()->clear_pending_exception();
}

static Value native_poll(ThreadState *thread, Value argument)
{
    StackRoot<TValue<List>> list(thread,
                                 TValue<List>::from_value_assumed(argument));
    VirtualMachine *vm = thread->get_machine();
    const auto before = vm->collection_statistics().full.count;
    vm->request_collection(CollectionKind::Full);
    thread->poll_safepoint();
    EXPECT_EQ(before + 1, vm->collection_statistics().full.count);
    EXPECT_EQ(thread, ThreadState::get_active_or_null());
    EXPECT_NE(nullptr, innermost_interpreted_frame());
    list.extract()->append(thread, Value::from_smi(42));
    return list.raw_value();
}

TEST(Interpreter, native_poll_repairs_native_and_managed_roots)
{
    test::VmTestContext context;
    ThreadState::ActivationScope active(context.thread());
    CodeObject *code =
        context.compile_file(L"def f():\n"
                             L"    xs = []\n"
                             L"    result = poll(xs)\n"
                             L"    return result is xs and xs[0] == 42\n"
                             L"f()\n");
    store_global_to_module_for_test(
        context, code, L"poll",
        make_intrinsic_function(&context.vm(), native_poll));
    EXPECT_EQ(Value::True(), context.thread()->run_clovervm_code_object(code));
}

TEST(Interpreter, nested_arguments_survive_collection_during_evaluation)
{
    test::VmTestContext context;
    ThreadState::ActivationScope active(context.thread());
    CodeObject *code = context.compile_file(LR"(
events = []

def mark(n):
    events.append(n)
    return [n]

def pair(a, b):
    return a, b

def target(a, b, c):
    return a, b, c

class Receiver:
    def method(self, a, b, c=7):
        return self, a, b, c

def run(receiver):
    first = []
    result = target(first, pair(mark(1), pair(mark(2), poll(mark(3)))), poll(mark(4)))
    assert result[0] is first
    assert result[1] == ([1], ([2], [3, 42]))
    assert result[2] == [4, 42]

    result = target(c=first, b=pair(mark(5), poll(mark(6))), a=mark(7))
    assert result[0] == [7] and result[1] == ([5], [6, 42])
    assert result[2] is first

    result = receiver.method(first, b=pair(mark(8), poll(mark(9))))
    assert result[0] is receiver and result[1] is first
    assert result[2] == ([8], [9, 42]) and result[3] == 7
    assert events == [1, 2, 3, 4, 5, 6, 7, 8, 9]

run(Receiver())
events.clear()
run(Receiver())
True
)");
    store_global_to_module_for_test(
        context, code, L"poll",
        make_intrinsic_function(&context.vm(), native_poll));
    EXPECT_EQ(Value::True(), context.thread()->run_clovervm_code_object(code));
}

TEST(Interpreter, expanded_call_site_recovers_after_duplicate_argument)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
calls = []

def target(a, b=7):
    calls.append(b)
    return a

def run():
    live = []
    for kwargs in ({"b": 1}, {"a": 2}, {}, {"b": 3}):
        try:
            result = target(live, **kwargs)
        except TypeError:
            assert "a" in kwargs
        else:
            assert "a" not in kwargs
            assert result is live
    assert calls == [1, 7, 3]

run()
True
)"));
}

TEST(Interpreter, call_intrinsic_one_arg_function)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"native_increment(41)\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_increment",
        make_intrinsic_function(&test_context.vm(), native_increment));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(42), actual);
}

TEST(Interpreter, call_intrinsic_two_arg_function)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"native_add(20, 22)\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_add",
        make_intrinsic_function(&test_context.vm(), native_add));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(42), actual);
}

TEST(Interpreter, builtin_intrinsic_method_defaults_are_used)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"Builtin.add3(5, 7)\n");
    TValue<String> class_name(
        test_context.vm().get_or_create_interned_string_value(L"Builtin"));
    ClassObject *cls = test_context.thread()->make_internal_raw<ClassObject>(
        test_context.thread(), class_name, 2, test_context.vm().object_class(),
        NativeLayoutId::Instance);
    TValue<Tuple> defaults = test_context.thread()->make_object_value<Tuple>(1);
    defaults.extract()->initialize_item_unchecked(test_context.thread(), 0,
                                                  Value::from_smi(30));
    BuiltinIntrinsicMethod methods[] = {with_defaults(
        builtin_intrinsic_method(L"add3", native_add_three), defaults)};
    ASSERT_TRUE(install_builtin_intrinsic_methods(&test_context.vm(), cls,
                                                  methods, std::size(methods))
                    .has_value());

    store_global_to_module_for_test(test_context, code_obj, L"Builtin",
                                    Value::from_oop(cls));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(42), actual);
}

TEST(Interpreter, native_exception_marker_materializes_stop_iteration)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"native_stop()\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_stop",
        make_intrinsic_function(&test_context.vm(),
                                native_stop_iteration_with_value));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(L"StopIteration: 123",
              format_pending_python_exception(test_context.thread()));

    ASSERT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    TValue<Exception> exception =
        test_context.thread()->pending_exception_object();
    ASSERT_TRUE(has_native_layout<StopIterationObject>(exception.raw_value()));
    StopIterationObject *stop_iteration =
        exception.raw_value().get_ptr<StopIterationObject>();
    EXPECT_EQ(Value::from_smi(123), stop_iteration->value);
}

TEST(Interpreter, native_exception_marker_unwinds_nested_frames)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"def call_stop():\n"
                                                     L"    native_stop()\n"
                                                     L"    return 99\n"
                                                     L"call_stop()\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_stop",
        make_intrinsic_function(&test_context.vm(),
                                native_stop_iteration_with_value));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    EXPECT_EQ(L"StopIteration: 123",
              format_pending_python_exception(test_context.thread()));

    ASSERT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    TValue<Exception> exception =
        test_context.thread()->pending_exception_object();
    ASSERT_TRUE(has_native_layout<StopIterationObject>(exception.raw_value()));
    StopIterationObject *stop_iteration =
        exception.raw_value().get_ptr<StopIterationObject>();
    EXPECT_EQ(Value::from_smi(123), stop_iteration->value);
}

TEST(Interpreter, catch_stop_iteration_as_exposes_value)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj =
        test_context.compile_file(L"result = 0\n"
                                  L"try:\n"
                                  L"    native_stop()\n"
                                  L"except StopIteration as e:\n"
                                  L"    result = e.value\n"
                                  L"result\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_stop",
        make_intrinsic_function(&test_context.vm(),
                                native_stop_iteration_with_value));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(123), actual);
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, raise_from_handler_sets_exception_context)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"try:\n"
                                                     L"    raise NameError\n"
                                                     L"except Exception:\n"
                                                     L"    raise ValueError\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"ValueError", L"");

    ASSERT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    TValue<Exception> exception =
        test_context.thread()->pending_exception_object();
    EXPECT_EQ(test_context.thread()->class_for_builtin_name(L"ValueError"),
              exception.extract()->get_shape()->get_class());

    TValue<String> context_name =
        test_context.vm().get_or_create_interned_string_value(L"__context__");
    Value context = exception.extract()->get_own_property(context_name);
    ASSERT_TRUE(has_native_layout<ExceptionObject>(context));
    EXPECT_EQ(test_context.thread()->class_for_builtin_name(L"NameError"),
              context.get_ptr<ExceptionObject>()->get_shape()->get_class());
}

TEST(Interpreter, bare_raise_without_active_exception_raises_runtime_error)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"raise\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"RuntimeError",
                               L"No active exception to reraise");

    ASSERT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    TValue<Exception> exception =
        test_context.thread()->pending_exception_object();
    EXPECT_EQ(test_context.thread()->class_for_builtin_name(L"RuntimeError"),
              exception.extract()->get_shape()->get_class());
}

TEST(Interpreter, try_finally_raise_chains_body_exception_as_context)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"try:\n"
                                                     L"    raise NameError\n"
                                                     L"finally:\n"
                                                     L"    raise ValueError\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"ValueError", L"");

    ASSERT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    TValue<Exception> exception =
        test_context.thread()->pending_exception_object();
    EXPECT_EQ(test_context.thread()->class_for_builtin_name(L"ValueError"),
              exception.extract()->get_shape()->get_class());

    TValue<String> context_name =
        test_context.vm().get_or_create_interned_string_value(L"__context__");
    Value context = exception.extract()->get_own_property(context_name);
    ASSERT_TRUE(has_native_layout<ExceptionObject>(context));
    EXPECT_EQ(test_context.thread()->class_for_builtin_name(L"NameError"),
              context.get_ptr<ExceptionObject>()->get_shape()->get_class());
}

TEST(Interpreter, bare_raise_in_exceptional_finally_reraises_body_exception)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"try:\n"
                                                     L"    raise NameError\n"
                                                     L"finally:\n"
                                                     L"    raise\n");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"NameError", L"");

    ASSERT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    TValue<Exception> exception =
        test_context.thread()->pending_exception_object();
    EXPECT_EQ(test_context.thread()->class_for_builtin_name(L"NameError"),
              exception.extract()->get_shape()->get_class());
}

TEST(Interpreter,
     exception_argument_formatting_is_deferred_and_preserves_pending_error)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> code(
        thread, context.compile_file(L"class Argument:\n"
                                     L"    def __init__(self):\n"
                                     L"        self.calls = 0\n"
                                     L"    def __str__(self):\n"
                                     L"        self.calls += 1\n"
                                     L"        raise ValueError\n"
                                     L"arg = Argument()\n"));
    ASSERT_FALSE(
        thread->run_clovervm_code_object(code.get()).is_exception_marker());
    Value arg = load_global_from_module_for_test(
        thread, code.get(), interned_string(thread, L"arg"));
    TValue<ClassObject> cls = TValue<ClassObject>::from_oop(
        thread->class_for_builtin_name(L"TypeError"));
    StackRoot<TValue<Exception>> exception(
        thread, make_exception_object_with_arg(thread, cls, arg));
    EXPECT_EQ(Value::from_smi(0),
              load_attr(thread, arg, interned_string(thread, L"calls")));
    EXPECT_EQ(arg, exception.extract()->args.extract()->item_unchecked(0));
    EXPECT_FALSE(thread->has_pending_exception());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    (void)thread->set_pending_exception_object(exception.value());
    EXPECT_EQ(L"TypeError: <exception str() failed>",
              format_pending_python_exception(thread));
    Value argument = exception.extract()->args.extract()->item_unchecked(0);
    EXPECT_EQ(Value::from_smi(1),
              load_attr(thread, argument, interned_string(thread, L"calls")));
    ASSERT_EQ(PendingExceptionKind::Object, thread->pending_exception_kind());
    EXPECT_EQ(exception.value(), thread->pending_exception_object());
    EXPECT_EQ(L"TypeError: <exception str() failed>",
              format_pending_python_exception(thread));
    EXPECT_EQ(exception.value(), thread->pending_exception_object());
}

TEST(Interpreter, exception_formatting_roots_original_during_collection)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    CodeObject *code = context.compile_file(LR"(
class Argument:
    def __str__(self):
        scratch = bytearray(128 * 1024)
        raise ValueError

raise TypeError(Argument())
)");
    ASSERT_NE(nullptr, code);
    ASSERT_TRUE(thread->run_clovervm_code_object(code).is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object, thread->pending_exception_kind());
    struct Observation
    {
        ExceptionObject *original;
        bool collected = false;
    } observation{thread->pending_exception_object().extract()};
    // Follow the exception without supplying the root under test.
    context.vm().set_safepoint_trace_observer_for_testing(
        [](void *opaque, const gc::CloverHeapAdapter &marks) {
            auto &state = *static_cast<Observation *>(opaque);
            ASSERT_NE(nullptr, state.original);
            state.original = static_cast<ExceptionObject *>(
                test::trace_survivor(marks, state.original));
            EXPECT_NE(nullptr, state.original);
        },
        &observation);
    context.vm().set_allocation_budget_for_testing(DefaultSlabSize);
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *,
           uint32_t, const PublishedFrameState &) {
            if(!thread->get_machine()->safepoint_requests().requested(
                   SafepointAction::AllocationPressure))
                return;
            auto &state = *static_cast<Observation *>(opaque);
            state.collected = true;
            EXPECT_FALSE(thread->has_pending_exception());
            bool rooted = false;
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                if(slot.load_pointer() == state.original)
                    rooted = true;
            });
            EXPECT_TRUE(rooted);
        },
        &observation);
    EXPECT_EQ(L"TypeError: <exception str() failed>",
              format_pending_python_exception(thread));
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    context.vm().set_safepoint_trace_observer_for_testing(nullptr, nullptr);
    EXPECT_TRUE(observation.collected);
    ASSERT_EQ(PendingExceptionKind::Object, thread->pending_exception_kind());
    EXPECT_EQ(observation.original,
              thread->pending_exception_object().extract());
}

TEST(Interpreter, unhandled_pending_exception_reports_class_and_message)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"native_boom()\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_boom",
        make_intrinsic_function(&test_context.vm(),
                                native_base_exception_with_message));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"BaseException",
                               L"boom");
}

TEST(Interpreter, native_exception_marker_requires_pending_exception)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"native_broken()\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_broken",
        make_intrinsic_function(&test_context.vm(),
                                native_marker_without_pending_exception));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"SystemError",
                               L"exception marker without pending exception");
}

TEST(Interpreter, raise_unwind_raises_exception_class)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    Value exception_class = Value::from_oop(
        test_context.thread()->class_for_builtin_name(L"Exception"));
    CodeObject *code_obj =
        make_raise_unwind_code(test_context, exception_class);

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"Exception", L"");
}

TEST(Interpreter, raise_unwind_raises_exception_object)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<Exception> exception = make_exception_object_with_string(
        active_thread(),
        TValue<ClassObject>::from_oop(
            test_context.thread()->class_for_builtin_name(L"ValueError")),
        L"boom");
    CodeObject *code_obj =
        make_raise_unwind_code(test_context, exception.raw_value());

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"ValueError", L"boom");
}

TEST(Interpreter, raise_unwind_rejects_non_exception)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj =
        make_raise_unwind_code(test_context, Value::from_smi(1));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_TRUE(actual.is_exception_marker());
    expect_thread_python_error(test_context.thread(), L"TypeError",
                               L"exceptions must derive from BaseException");
}

TEST(Interpreter, builtin_module_lookup)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj = test_context.compile_file(L"range\n");

    TValue<String> name =
        test_context.vm().get_or_create_interned_string_value(L"range");

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(NativeLayoutId::Function,
              actual.get_ptr<Object>()->native_layout_id());
    EXPECT_EQ(actual, load_global_from_module_for_test(test_context.thread(),
                                                       code_obj, name));
}

TEST(Interpreter,
     builtins_module_attribute_read_write_delete_use_module_storage)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    CodeObject *code_obj =
        test_context.compile_file(L"result = __builtins__.range(1)\n"
                                  L"__builtins__.module_attr_probe = 42\n"
                                  L"written = __builtins__.module_attr_probe\n"
                                  L"del __builtins__.module_attr_probe\n");

    Value run_result =
        test_context.thread()->run_clovervm_code_object(code_obj);
    ASSERT_FALSE(run_result.is_exception_marker());

    TValue<String> result_name =
        test_context.vm().get_or_create_interned_string_value(L"result");
    Value result = load_global_from_module_for_test(test_context.thread(),
                                                    code_obj, result_name);
    ASSERT_TRUE(result.is_ptr());
    EXPECT_EQ(NativeLayoutId::RangeIterator,
              result.get_ptr<Object>()->native_layout_id());

    TValue<String> written_name =
        test_context.vm().get_or_create_interned_string_value(L"written");
    EXPECT_EQ(Value::from_smi(42),
              load_global_from_module_for_test(test_context.thread(), code_obj,
                                               written_name));

    TValue<String> probe_name =
        test_context.vm().get_or_create_interned_string_value(
            L"module_attr_probe");
    ModuleObject *builtins =
        test_context.vm().global_builtins_module().extract();
    EXPECT_EQ(Value::not_present(), builtins->get_own_property(probe_name));
}

TEST(Interpreter, trusted_python_builtins_are_installed)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    ModuleObject *builtins =
        test_context.vm().global_builtins_module().extract();

    struct ExpectedBuiltin
    {
        const wchar_t *name;
        const wchar_t *docstring;
    };

    constexpr ExpectedBuiltin expected_builtins[] = {
        {L"iter",
         L"iter(iterable) -> iterator\n"
         L"iter(callable, sentinel) -> iterator\n"
         L"\n"
         L"Get an iterator from an object.  In the first form, the argument "
         L"must\n"
         L"supply its own iterator, or be a sequence.\n"
         L"In the second form, the callable is called until it returns the "
         L"sentinel."},
        {L"next",
         L"next(iterator[, default])\n"
         L"\n"
         L"Return the next item from the iterator. If default is given and "
         L"the iterator\n"
         L"is exhausted, it is returned instead of raising StopIteration."},
        {L"repr",
         L"Return the canonical string representation of the object.\n"
         L"\n"
         L"For many object types, including most builtins, eval(repr(obj)) "
         L"== obj."},
        {L"hash", L"Return the hash value for the object."},
        {L"len", L"Return the number of items in a container."},
        {L"globals",
         L"Return the dictionary containing the current scope's global "
         L"variables."},
        {L"print",
         L"print(*args, sep=' ', end='\\n', file=None, flush=False)\n"
         L"\n"
         L"Print the values to a stream, or to sys.stdout by default."},
    };

    for(const ExpectedBuiltin &expected: expected_builtins)
    {
        TValue<String> name_value =
            test_context.vm().get_or_create_interned_string_value(
                expected.name);
        Value value =
            load_module_global(test_context.thread(), builtins, name_value);
        ASSERT_TRUE(value.is_ptr());
        EXPECT_EQ(NativeLayoutId::Function,
                  value.get_ptr<Object>()->native_layout_id());
        TValue<Function> function = TValue<Function>::from_value_assumed(value);
        Optional<TValue<String>> docstring =
            function.extract()->docstring.value();
        ASSERT_TRUE(docstring.has_value());
        EXPECT_STREQ(expected.docstring,
                     cl_test_string_to_wstring(docstring.value()).c_str());
    }
}

TEST(Interpreter, membership_fallback_helper_is_vm_owned_and_hidden)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<Function> iter_fallback =
        test_context.vm().membership_iter_fallback_function();
    TValue<Function> sequence_fallback =
        test_context.vm().membership_sequence_fallback_function();
    EXPECT_EQ(NativeLayoutId::Function,
              iter_fallback.raw_value().get_ptr<Object>()->native_layout_id());
    EXPECT_EQ(
        NativeLayoutId::Function,
        sequence_fallback.raw_value().get_ptr<Object>()->native_layout_id());

    TValue<String> iter_helper_name =
        test_context.vm().get_or_create_interned_string_value(
            L"_clover_iter_membership_fallback");
    TValue<String> sequence_helper_name =
        test_context.vm().get_or_create_interned_string_value(
            L"_clover_sequence_membership_fallback");
    ModuleObject *builtins =
        test_context.vm().global_builtins_module().extract();
    EXPECT_EQ(Value::not_present(),
              builtins->get_own_property(iter_helper_name));
    EXPECT_EQ(Value::not_present(),
              builtins->get_own_property(sequence_helper_name));
    expect_python_error(L"_clover_iter_membership_fallback\n", L"NameError",
                        L"name '_clover_iter_membership_fallback' is not "
                        L"defined");
    expect_python_error(L"_clover_sequence_membership_fallback\n", L"NameError",
                        L"name '_clover_sequence_membership_fallback' is not "
                        L"defined");
}

TEST(Interpreter, builtin_module_exposes_singleton_values)
{
    test::VmTestContext test_context;
    ModuleObject *builtins =
        test_context.vm().global_builtins_module().extract();

    EXPECT_EQ(
        Value::True(),
        builtins->get_own_property(
            test_context.vm().get_or_create_interned_string_value(L"True")));
    EXPECT_EQ(
        Value::False(),
        builtins->get_own_property(
            test_context.vm().get_or_create_interned_string_value(L"False")));
    EXPECT_EQ(
        Value::None(),
        builtins->get_own_property(
            test_context.vm().get_or_create_interned_string_value(L"None")));
}

TEST(Interpreter, generic_special_method_preserves_explicit_arguments)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    auto name = context.vm().get_or_create_interned_string_value(
        L"<test-special-method>");
    ModuleObject *module = context.make_test_module_object(
        name, context.vm().global_builtins_module().raw_value());
    StackRoot<TValue<ModuleObject>> module_owner(
        context.thread(), TValue<ModuleObject>::from_oop(module));
    auto code = context.thread()->compile_in_module(
        LR"(
class Callable:
    def __call__(self, *args):
        return args

class Hook:
    def __get__(self, obj, owner):
        assert obj is receiver and owner is Receiver
        return Callable()

class Receiver:
    hook = Hook()

receiver = Receiver()
receiver.hook = None
assert __clover_call_special__(receiver, "hook", TypeError, "missing") == ()
assert __clover_call_special__(receiver, "hook", TypeError, "missing", 11) == (11,)
assert __clover_call_special__(receiver, "hook", TypeError, "missing", 11, 22) == (11, 22)
assert __clover_call_special__(receiver, "hook", TypeError, "missing", 11, 22, 33) == (11, 22, 33)
try:
    __clover_call_special__(receiver, "absent", IndexError, "missing hook", 11)
except IndexError as caught:
    assert str(caught) == "missing hook"
else:
    assert False
True
)",
        StartRule::File, module, LanguageMode::TrustedCloverExtensions);
    ASSERT_TRUE(code.has_value());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_EQ(Value::True(),
              context.thread()->run_clovervm_code_object(code.value()));
}

TEST(Interpreter, user_code_cannot_use_clover_call_special_as_intrinsic)
{
    expect_python_error(
        L"__clover_call_special__(1, \"__repr__\", TypeError, \"missing\")\n",
        L"NameError", L"name '__clover_call_special__' is not defined");
}

TEST(Interpreter, user_code_cannot_use_clover_globals_as_intrinsic)
{
    expect_python_error(L"__clover_globals__()\n", L"NameError",
                        L"name '__clover_globals__' is not defined");
}

TEST(Interpreter, user_code_cannot_use_clover_locals_as_intrinsic)
{
    expect_python_error(L"__clover_locals__()\n", L"NameError",
                        L"name '__clover_locals__' is not defined");
}

TEST(Interpreter, user_code_cannot_use_clover_ternary_pow_as_intrinsic)
{
    expect_python_error(L"__clover_ternary_pow__(2, 3, 5)\n", L"NameError",
                        L"name '__clover_ternary_pow__' is not defined");
}

TEST(Interpreter, globals_slotdict_excludes_builtin_fallbacks)
{
    expect_python_error(L"globals()[\"len\"]\n", L"KeyError", L"");
}

TEST(Interpreter, main_module_reloads_after_sys_modules_equality)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    ASSERT_EQ(Value::True(), context.run_file(LR"(
import sys
class Key:
    def __hash__(self): return hash('__main__')
    def __eq__(self, other): return other == '__main__'
del sys.modules['__main__']
sys.modules[Key()] = None
True
)"));

    StackRoot<TValue<ModuleObject>> replacement(
        thread, TValue<ModuleObject>::from_oop(context.make_test_module_object(
                    interned_string(thread, L"replacement"),
                    context.vm().global_builtins_module().raw_value())));
    struct Rewrite
    {
        Borrowed<TValue<ModuleObject>> replacement;
        TValue<String> callback;
        TValue<String> name;
        bool done = false;
    } rewrite{replacement.borrow(), interned_string(thread, L"__eq__"),
              interned_string(thread, L"__main__")};
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *code,
           uint32_t, const PublishedFrameState &) {
            auto &state = *static_cast<Rewrite *>(opaque);
            if(state.done || code->name.value() != state.callback)
                return;
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                HeapObject *object = slot.load_pointer();
                if(object &&
                   object->native_layout_id() == NativeLayoutId::ModuleObject &&
                   static_cast<ModuleObject *>(object)->get_name_binding() ==
                       state.name.raw_value())
                {
                    slot.rewrite_pointer(state.replacement.extract());
                    state.done = true;
                }
            });
        },
        &rewrite);
    TValue<ModuleObject> module =
        thread->make_main_module(Value::not_present());
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    context.vm().stop_forcing_safepoints();
    ASSERT_TRUE(rewrite.done);
    EXPECT_EQ(replacement.value(), module);
    Expected<Value> stored =
        context.vm().imported_modules().extract()->get_item_for_str(
            thread, rewrite.name);
    ASSERT_FALSE(stored.has_exception());
    EXPECT_EQ(replacement.raw_value(), stored.value());
}

TEST(Interpreter, main_module_file_sets_file_not_name)
{
    test::VmTestContext test_context;

    CodeObject *code = test_context.thread()
                           ->compile(L"(__name__, __file__)\n", StartRule::File,
                                     L"/tmp/script.py")
                           .value();
    Value result = test_context.thread()->run_clovervm_code_object(code);
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *tuple = result.get_ptr<Tuple>();
    ASSERT_EQ(2, tuple->size());

    Value name = tuple->item_unchecked(0);
    ASSERT_TRUE(has_native_layout<String>(name));
    EXPECT_STREQ(L"__main__",
                 string_as_wchar_t(TValue<String>::from_value_assumed(name)));

    Value file = tuple->item_unchecked(1);
    ASSERT_TRUE(has_native_layout<String>(file));
    EXPECT_STREQ(L"/tmp/script.py",
                 string_as_wchar_t(TValue<String>::from_value_assumed(file)));
}

TEST(Interpreter, globals_slotdict_rejects_non_string_keys)
{
    expect_python_error(L"globals()[1] = 2\n", L"TypeError",
                        L"slotdict keys must be strings");
    expect_python_error(L"globals()[1]\n", L"TypeError",
                        L"slotdict keys must be strings");
    expect_python_error(L"del globals()[1]\n", L"TypeError",
                        L"slotdict keys must be strings");
}

TEST(Interpreter, globals_slotdict_class_is_not_builtin_binding)
{
    expect_python_error(L"slotdict\n", L"NameError",
                        L"name 'slotdict' is not defined");
}

TEST(Interpreter, locals_slotdict_excludes_builtin_fallbacks)
{
    expect_python_error(L"locals()[\"len\"]\n", L"KeyError", L"");
}

TEST(Interpreter, locals_builtin_is_unimplemented_in_function_scope)
{
    expect_python_error(L"def f():\n"
                        L"    return locals()\n"
                        L"f()\n",
                        L"NotImplementedError",
                        L"locals() is only implemented for module scope");
}

TEST(Interpreter, not_implemented_error_inherits_runtime_error)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Value result = context.run_file(LR"(
assert NotImplementedError.__bases__ == (RuntimeError,)
assert issubclass(NotImplementedError, RuntimeError)
assert issubclass(NotImplementedError, Exception)
assert not hasattr(__builtins__, 'UnimplementedError')
error = NotImplementedError('not supported', 42)
assert error.args == ('not supported', 42)
assert error.__class__ is NotImplementedError
try:
    raise error
except RuntimeError as caught:
    assert caught is error
else:
    raise AssertionError
class CustomError(NotImplementedError):
    pass
try:
    raise CustomError('custom')
except NotImplementedError as caught:
    assert caught.args == ('custom',)
else:
    raise AssertionError
def unsupported():
    return locals()
try:
    unsupported()
except RuntimeError as caught:
    assert caught.__class__ is NotImplementedError
    assert caught.args == ('locals() is only implemented for module scope',)
else:
    raise AssertionError
True
)");
    ASSERT_FALSE(result.is_exception_marker())
        << string_as_wchar_t(test::native_exception_message(
               context.thread()->pending_exception_object()));
    EXPECT_EQ(Value::True(), result);
}

TEST(Interpreter, dir_without_arguments_propagates_locals_error)
{
    expect_python_error(L"dir()\n", L"NotImplementedError",
                        L"locals() is only implemented for module scope");
}

TEST(Interpreter, slotdict_hides_virtual_special_descriptors)
{
    expect_python_error(L"class C:\n"
                        L"    pass\n"
                        L"c = C()\n"
                        L"c.__dict__[\"__class__\"]\n",
                        L"KeyError", L"");
    expect_python_error(L"class C:\n"
                        L"    pass\n"
                        L"c = C()\n"
                        L"c.__dict__[\"__dict__\"]\n",
                        L"KeyError", L"");
}

TEST(Interpreter, tuple_constructor_rejects_noniterable_and_custom_init)
{
    expect_python_error(L"class C(tuple): pass\nC(1)\n", L"TypeError",
                        L"object is not iterable");
    expect_python_error(L"class C(tuple):\n"
                        L"    def __init__(self, *, required):\n"
                        L"        raise AssertionError\n"
                        L"C()\n",
                        L"TypeError", L"object is not callable");
}

TEST(Interpreter, exception_default_allocation_preserves_native_storage)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
assert BaseException().__class__ is BaseException
assert Exception().__class__ is Exception
assert ValueError().__class__ is ValueError
assert isinstance(Exception().args, tuple)
assert len(Exception().args) == 0
class E(Exception): pass
class F(E): pass
f = F()
assert f.__class__ is F
assert len(f.args) == 0
f.extra = 42
assert f.extra == 42
assert f.__dict__["extra"] == 42
class G(Exception):
    def __init__(self, value=7, *, other=9):
        assert isinstance(self.args, tuple)
        self.value = value
        self.other = other
assert G().value == 7
assert G().args == ()
g = G(11, other=13)
assert g.value == 11
assert g.other == 13
assert g.args == (11,)
try:
    raise f
except F as caught:
    assert caught is f
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, exception_default_allocation_propagates_initializer_errors)
{
    expect_python_error(L"class E(Exception):\n"
                        L"    def __init__(self):\n"
                        L"        raise ValueError\n"
                        L"E()\n",
                        L"ValueError", L"");
    expect_python_error(L"class E(Exception):\n"
                        L"    def __init__(self):\n"
                        L"        return 1\n"
                        L"E()\n",
                        L"TypeError",
                        L"__init__ should return None, not a value");
}

TEST(Interpreter, stop_iteration_default_allocation_preserves_native_storage)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
s = StopIteration()
assert s.__class__ is StopIteration
assert isinstance(s.args, tuple)
assert len(s.args) == 0
assert s.value is None
class E(Exception): pass
class C(E, StopIteration): pass
class D(C): pass
class S(StopIteration): pass
class F(S, Exception): pass
for cls in (C, D, F):
    s = cls()
    assert s.__class__ is cls
    assert len(s.args) == 0
    assert s.value is None
    s.extra = 42
    assert s.extra == 42
    assert s.__dict__["extra"] == 42
class G(StopIteration):
    def __init__(self, value=7, *, other=9):
        assert self.value is None
        assert isinstance(self.args, tuple)
        self.extra = value
        self.other = other
class H(G): pass
assert H().extra == 7
assert H().args == ()
s = H(11, other=13)
assert s.extra == 11
assert s.other == 13
assert s.args == (11,)
assert s.value is None
try:
    raise s
except H as caught:
    assert caught is s
    assert caught.value is None
def replacement(self, value):
    self.extra = value + 1
G.__init__ = replacement
assert H(20).extra == 21
del G.__init__
s = H()
assert s.__class__ is H
assert s.value is None
assert len(s.args) == 0
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter,
     stop_iteration_default_allocation_propagates_initializer_errors)
{
    expect_python_error(L"class S(StopIteration):\n"
                        L"    def __init__(self):\n"
                        L"        raise ValueError\n"
                        L"S()\n",
                        L"ValueError", L"");
    expect_python_error(L"class S(StopIteration):\n"
                        L"    def __init__(self):\n"
                        L"        return 1\n"
                        L"S()\n",
                        L"TypeError",
                        L"__init__ should return None, not a value");
}

TEST(Interpreter, native_exception_initializers_pack_arguments)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"PY(
class E(Exception): pass
class S(StopIteration): pass
class Mixed(E, StopIteration): pass
for cls in (BaseException, Exception, ValueError, E, StopIteration, S, Mixed):
    for args in ((), (None,), ("hello",), ("hello", 42)):
        # Explicit arities exercise the constructor binder without unpacking.
        if len(args) == 0:
            error = cls()
        elif len(args) == 1:
            error = cls(args[0])
        else:
            error = cls(args[0], args[1])
        assert error.__class__ is cls
        assert len(error.args) == len(args)
        for index in range(len(args)):
            assert error.args[index] is args[index]
        assert isinstance(error.args, tuple)
        if isinstance(error, StopIteration):
            if len(args):
                assert error.value is args[0]
            else:
                assert error.value is None
        error.extra = 17
        assert error.__dict__["extra"] == 17
        try:
            raise error
        except cls as caught:
            assert caught is error
assert str(Exception()) == ""
assert str(Exception("hello")) == "hello"
assert str(Exception("hello", 42)) == "('hello', 42)"
assert repr(Exception("hello", 42)) == "Exception('hello', 42)"
assert repr(StopIteration(42)) == "StopIteration(42)"
)PY");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, native_exception_initializers_support_reinitialization)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class S(StopIteration): pass
s = S("old")
assert s.__init__("new", 42) is None
assert len(s.args) == 2
assert s.args[0] == "new"
assert s.args[1] == 42
assert s.value == "new"
assert BaseException.__init__(s, "base") is None
assert len(s.args) == 1
assert s.args[0] == "base"
assert s.value == "new"
assert Exception.__init__(s) is None
assert len(s.args) == 0
assert s.value == "new"
assert StopIteration.__init__(s) is None
assert len(s.args) == 0
assert s.value is None
item = [1, 2]
assert s.__init__(item, item) is None
assert s.args[0] is item
assert s.args[1] is item
assert s.value is item
# The stored fields retain their values after the callback frame is gone.
del item
assert len(s.value) == 2
assert s.value[0] == 1
assert s.value[1] == 2
assert s.__init__() is None
assert s.value is None
error = Exception("old")
assert error.__init__(1, 2, 3) is None
assert len(error.args) == 3
assert error.args[0] == 1
assert error.args[1] == 2
assert error.args[2] == 3
assert error.__init__() is None
assert len(error.args) == 0
try:
    error.args = (1,)
except AttributeError:
    pass
else:
    raise AssertionError
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, native_exception_initializers_validate_receivers)
{
    expect_python_error(
        L"BaseException.__init__(object())\n", L"TypeError",
        L"BaseException.__init__ expects an exception receiver");
    expect_python_error(
        L"Exception.__init__(1)\n", L"TypeError",
        L"BaseException.__init__ expects an exception receiver");
    expect_python_error(
        L"StopIteration.__init__(Exception())\n", L"TypeError",
        L"StopIteration.__init__ expects a StopIteration receiver");
    expect_python_error(
        L"StopIteration.__init__(None)\n", L"TypeError",
        L"StopIteration.__init__ expects a StopIteration receiver");
}

TEST(Interpreter,
     native_exception_initializers_reject_keywords_without_mutation)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class E(Exception): pass
class S(StopIteration): pass
for cls in (BaseException, Exception, StopIteration, E, S):
    try:
        cls(args=1)
    except TypeError:
        pass
    else:
        raise AssertionError
    error = cls("old")
    try:
        error.__init__("new", value=42)
    except TypeError:
        pass
    else:
        raise AssertionError
    assert len(error.args) == 1
    assert error.args[0] == "old"
    if isinstance(error, StopIteration):
        assert error.value == "old"
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, native_exception_initializer_inheritance_invalidates_thunks)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class E(Exception): pass
class F(E): pass
class S(StopIteration): pass
class T(S): pass
f = F(1, 2)
assert len(f.args) == 2
assert f.args[0] == 1
assert f.args[1] == 2
assert T(1, 2).value == 1
def replacement(self, value):
    BaseException.__init__(self, value + 1)
    self.extra = value
E.__init__ = replacement
S.__init__ = replacement
f = F(7)
assert len(f.args) == 1
assert f.args[0] == 8
s = T(7)
assert len(s.args) == 1
assert s.args[0] == 8
assert s.value is None
assert s.extra == 7
del E.__init__
del S.__init__
f = F(9, 10)
assert len(f.args) == 2
assert f.args[0] == 9
assert f.args[1] == 10
s = T(9, 10)
assert len(s.args) == 2
assert s.args[0] == 9
assert s.args[1] == 10
assert s.value == 9
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_initializer_preserves_class_payload_and_attributes)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"PY(
class L(list): pass
class M(L): pass
for cls in (list, L, M):
    empty = cls()
    assert empty.__class__ is cls
    assert len(empty) == 0
    for source in ((1, 2), [1, 2], range(1, 3)):
        value = cls(source)
        assert value.__class__ is cls
        assert len(value) == 2
        assert value[0] == 1
        assert value[1] == 2
        if cls is not list:
            value.extra = 42
            assert value.__dict__["extra"] == 42
        assert value.copy().__class__ is list
        assert value[:].__class__ is list
        assert (value + [3]).__class__ is list
        value.append(3)
        assert value.pop() == 3
        assert len(value) == 2
class Hostile(list):
    def clear(self): raise AssertionError
    def append(self, item): raise AssertionError
h = Hostile((1, 2))
assert h[0] == 1
assert h[1] == 2
assert list.__init__(h, (3,)) is None
assert len(h) == 1
assert h[0] == 3
assert repr(h) == "[3]"
)PY");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_initializer_reinitialization_and_partial_errors)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
value = list((9,))
assert value.__init__() is None
assert len(value) == 0
assert value.__init__((1, 2)) is None
assert len(value) == 2
assert value.__init__(value) is None
assert len(value) == 0
value.__init__((1, 2))
iterator = iter(value)
value.__init__(iterator)
assert len(value) == 0
value.__init__((9,))
try:
    value.__init__(None)
except TypeError:
    pass
else:
    raise AssertionError
assert len(value) == 0
class Broken:
    def __init__(self): self.index = 0
    def __iter__(self): return self
    def __next__(self):
        self.index += 1
        if self.index == 1: return 42
        raise ValueError("broken")
value.__init__((9,))
try:
    value.__init__(Broken())
except ValueError as error:
    assert error.args[0] == "broken"
else:
    raise AssertionError
assert len(value) == 1
assert value[0] == 42
class Inspect:
    def __iter__(self):
        assert len(value) == 0
        return iter((7, 8))
value.__init__(Inspect())
assert len(value) == 2
assert value[1] == 8
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_initializer_argument_errors_precede_mutation)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
value = list((9,))
for mode in range(3):
    try:
        if mode == 0: value.__init__((1,), (2,))
        elif mode == 1: value.__init__(iterable=(1,))
        else: list(iterable=(1,))
    except TypeError:
        pass
    else:
        raise AssertionError
    assert len(value) == 1
    assert value[0] == 9
)");
    ASSERT_FALSE(result.is_exception_marker());
    expect_python_error(L"list.__init__(object())\n", L"TypeError",
                        L"list.clear expects a list receiver");
}

TEST(Interpreter,
     list_initializer_private_dependency_survives_builtin_rebinding)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
import builtins
List = list
class L(List): pass
builtins.list = None
try:
    value = L((1, 2))
    assert len(value) == 2
    assert value[1] == 2
    value.__init__((3,))
    assert len(value) == 1
    assert value[0] == 3
finally:
    builtins.list = List
assert not hasattr(builtins, "_clover_list_init")
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, list_initializer_override_and_invalidation)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class L(list): pass
class M(L): pass
assert M((1,))[0] == 1
def replacement(self, value=7, *, other=9):
    assert len(self) == 0
    list.append(self, value)
    self.other = other
L.__init__ = replacement
m = M(11, other=13)
assert m[0] == 11
assert m.other == 13
assert M()[0] == 7
del L.__init__
assert M((17,))[0] == 17
class F(list):
    def __init__(self): raise ValueError("bad")
try:
    F()
except ValueError:
    pass
else:
    raise AssertionError
)");
    ASSERT_FALSE(result.is_exception_marker());
    expect_python_error(L"class L(list):\n"
                        L"    def __init__(self): return 1\nL()\n",
                        L"TypeError",
                        L"__init__ should return None, not a value");
    expect_python_error(L"class L(list):\n"
                        L"    def __new__(cls): return []\nL()\n",
                        L"TypeError", L"object is not callable");
}

TEST(Interpreter, int_subclass_construction_preserves_class_and_attributes)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"PY(
class I(int): pass
class J(I): pass
for cls in (I, J):
    assert cls().__class__ is cls
    assert cls() == 0
    for value in (0, 1, -1, True, False, 12345, -(2**61), 2**61, 2**100, -(2**100), "42", "-1267650600228229401496703205376"):
        x = cls(value)
        assert x.__class__ is cls
        assert x == int(value)
        assert str(x) == str(int(value))
        assert hash(x) == hash(int(value))
        x.extra = 42
        assert x.__dict__["extra"] == 42
        y = cls(x)
        assert y.__class__ is cls
        assert y == x
        assert y is not x
        assert not hasattr(y, "extra")
        direct = int.__new__(cls, value)
        assert direct.__class__ is cls
        assert direct == x
assert b"ab"[I(1)] == 98
assert bytes((I(97), I(98)))[1] == 98
)PY");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, int_subclass_operations_return_exact_integers)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class I(int): pass
for value in (0, 1, -1, 2**100, -(2**100)):
    x = I(value)
    x.extra = 42
    for result in (int(x), int.__new__(int, x), +x, -x, abs(x), ~x,
                   x + 0, x - 0, x * 1, x // 1, x % 3, x << 0,
                   x >> 0, x | 0, x & x, x ^ 0, x ** 1):
        assert result.__class__ is int
        assert result is not x
        assert not hasattr(result, "extra")
    assert int(x) == value
    assert +x == value
    assert abs(x) == abs(value)
    assert hash(x) == hash(value)
    assert {x: "found"}[value] == "found"
# Repeat at shared unary call sites, alternating exact ints and subclasses.
for value in (2**100, I(2**100), 7, I(7), 2**100, I(2**100)):
    assert abs(value).__class__ is int
    assert (+value).__class__ is int
class Override(I):
    def __pos__(self): return "positive override"
    def __abs__(self): return "abs override"
assert +Override(1) == "positive override"
assert abs(Override(1)) == "abs override"
large = 2**100
assert int(large) is large
assert (+large) is large
assert abs(large) is large
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, int_new_reports_class_errors_like_cpython)
{
    expect_python_error(L"int.__new__(float, 4)\n", L"TypeError",
                        L"int.__new__(float): float is not a subtype of int");
    expect_python_error(L"class F(float): pass\nint.__new__(F, 4)\n",
                        L"TypeError",
                        L"int.__new__(F): F is not a subtype of int");
    expect_python_error(L"int.__new__(bool, 4)\n", L"TypeError",
                        L"int.__new__(bool) is not safe, use bool.__new__()");
    expect_python_error(L"int.__new__(1, 4)\n", L"TypeError",
                        L"int.__new__(X): X is not a type object (int)");
    expect_python_error(L"int.__new__(None, 4)\n", L"TypeError",
                        L"int.__new__(X): X is not a type object (NoneType)");
    expect_python_error(L"class I(int): pass\nI('bad')\n", L"ValueError",
                        L"invalid literal for int()");
    expect_python_error(
        L"class I(int): pass\nI(None)\n", L"TypeError",
        L"int() argument must be a string, a bytes-like object or a real "
        L"number, not 'NoneType'");
}

TEST(Interpreter, int_float_conversion_uses_payload_despite_subclass_overrides)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class F(float):
    def __int__(self): raise AssertionError
    def __index__(self): raise AssertionError
class I(int): pass
value = F(-3.75)
assert int(value) == -3
assert int.__new__(int, value) == -3
assert float.__int__(value) == -3
assert I(value) == -3
assert I(value).__class__ is I
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, int_subclass_new_invalidation_and_combined_boundary)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class I(int): pass
class J(I): pass
assert J(7).__class__ is J
def replacement(cls, value=9): return value
I.__new__ = replacement
assert J() == 9
assert J(11) == 11
del I.__new__
x = J(13)
assert x.__class__ is J
assert x == 13
class Combined(int):
    def __init__(self): raise AssertionError
try:
    Combined()
except TypeError:
    pass
else:
    raise AssertionError
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, bytes_subclass_construction_and_attributes)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
class B(bytes): pass
class C(B): pass
class Mixin: pass
class Mixed(B, Mixin): pass
class I(int): pass
class L(list): pass
for cls in (bytes, B, C, Mixed):
    assert cls().__class__ is cls
    assert cls() == b""
    for source in (b"", b"abc", b"\x00\xff", [], [0, 255], (),
                   (97, 98), [I(97), I(98)], L([97, 98])):
        x = cls(source)
        assert x.__class__ is cls
        assert x == bytes(source)
        direct = bytes.__new__(cls, source)
        assert direct.__class__ is cls
        assert direct == x
        if cls is not bytes:
            x.extra = 42
            assert x.__dict__["extra"] == 42
            y = cls(x)
            assert y.__class__ is cls
            assert y is not x
            assert not hasattr(y, "extra")
original = b"abc"
assert bytes(original) is original
x = B(original)
assert bytes(x).__class__ is bytes
assert bytes(x) == original
assert bytes(x) is not x
assert {x: 42}[original] == 42
assert hash(x) == hash(original)
assert x[0] == 97
assert x[-1] == 99
assert b"b" in x
assert x.find(b"b") == 1
assert x.startswith(b"a")
for value in (x[:], x[1:], x + b"", b"" + x,
              x.replace(b"missing", b"x"), x.removeprefix(b"missing"),
              x.removesuffix(b"missing")):
    assert value.__class__ is bytes
assert len(B([0, 255])) == 2
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, bytes_new_class_and_source_errors)
{
    expect_python_error(L"bytes.__new__(int, b'x')\n", L"TypeError",
                        L"bytes.__new__(int): int is not a subtype of bytes");
    expect_python_error(L"bytes.__new__(1, b'x')\n", L"TypeError",
                        L"bytes.__new__(X): X is not a type object (int)");
    expect_python_error(L"bytes.__new__(None, b'x')\n", L"TypeError",
                        L"bytes.__new__(X): X is not a type object (NoneType)");
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
class B(bytes): pass
class C(B): pass
for cls in (bytes, B, C):
    assert cls() == b""
    assert cls().__class__ is cls
    assert bytes.__new__(cls) == b""
    assert bytes.__new__(cls).__class__ is cls
    for source in ([-1], [256], (2**100,), [1, -1]):
        try: cls(source)
        except ValueError as e: assert str(e) == "bytes must be in range(0, 256)"
        else: raise AssertionError
    for source in ([True], [1.0], ["x"], (None,)):
        try: cls(source)
        except TypeError as e: assert str(e) == "bytes item must be an integer"
        else: raise AssertionError
    for source in (None, 1.5, "text", range(3)):
        try: cls(source)
        except TypeError as e: assert str(e) == "cannot convert object to bytes"
        else: raise AssertionError
    try: bytes.__new__(cls, None)
    except TypeError as e: assert str(e) == "cannot convert object to bytes"
    else: raise AssertionError
    for mode in range(3):
        try:
            if mode == 0: cls(b"a", b"b")
            elif mode == 1: cls(source=b"a")
            else: cls("text", "utf-8")
        except TypeError: pass
        else: raise AssertionError
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, bytes_new_invalidation_and_deferred_protocol_boundary)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
class B(bytes): pass
class C(B): pass
assert C(b"abc").__class__ is C
def replacement(cls, source=b"replacement"): return source
B.__new__ = replacement
assert C() == b"replacement"
assert C(11) == 11
del B.__new__
assert C(b"restored").__class__ is C
assert C(b"restored") == b"restored"
class Override(bytes):
    def __bytes__(self): raise AssertionError
x = Override(b"raw")
assert bytes(x) == b"raw"
assert B(x) == b"raw"
class Source:
    def __bytes__(self): return b"custom"
try: B(Source())
except TypeError: pass
else: raise AssertionError
class Combined(bytes):
    def __init__(self): raise AssertionError
try: Combined()
except TypeError: pass
else: raise AssertionError
)py");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, str_subclass_construction_and_attributes)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class S(str): pass
class T(S): pass
class Mixin: pass
class Mixed(S, Mixin): pass
for cls in (str, S, T, Mixed):
    assert cls().__class__ is cls
    assert cls() == ""
    for value in ("", "hello", "caf\u00e9\U0001f600", "a\x00b", 0, -123, True, 2**100):
        x = cls(value)
        assert x.__class__ is cls
        assert x == str(value)
        direct = str.__new__(cls, value)
        assert direct.__class__ is cls
        assert direct == x
        if cls is not str:
            x.extra = 42
            assert x.__dict__["extra"] == 42
            y = cls(x)
            assert y is not x
            assert y.__class__ is cls
            assert not hasattr(y, "extra")
original = "hello"
assert str(original) is original
x = S(original)
assert str(x).__class__ is str
assert str(x) is not x
assert str.__str__(original) is original
assert str.__str__(x).__class__ is str
assert str.__str__(x) == original
assert {x: 42}[original] == 42
for value in (x[:], x[0], x + "", "" + x, x.lower(), x.upper(),
              x.strip(), x.replace("missing", "x"), x.removeprefix("missing"),
              x.removesuffix("missing"), x.join(("a", "b"))):
    assert value.__class__ is str
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, str_subclass_conversion_callbacks)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class S(str):
    def __str__(self): return "override"
x = S("raw")
assert str(x) == "override"
assert str.__new__(str, x) == "override"
assert S(x) == "override"
assert str.__str__(x) == "raw"
assert str.__str__(x).__class__ is str
class Plain(str): pass
text = Plain("callback result")
class Source:
    def __str__(self): return text
assert str(Source()) is text
converted = S(Source())
assert converted.__class__ is S
assert converted == text
assert converted is not text
class Bad:
    def __str__(self): return 42
class Raises:
    def __str__(self): raise ValueError("conversion failed")
for cls in (str, Plain):
    try: cls(Bad())
    except TypeError as e: assert str(e) == "__str__ returned non-str"
    else: raise AssertionError
    try: cls(Raises())
    except ValueError as e: assert str(e) == "conversion failed"
    else: raise AssertionError
class Reentrant:
    def __str__(self):
        nested = Plain(123)
        nested.extra = "kept alive"
        return nested
assert Plain(Reentrant()) == "123"
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, str_subclass_reloads_class_after_conversion)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    Value data = context.run_file(LR"(
class Original(str): pass
class Replacement(str): pass
class Source:
    def __str__(self):
        return "converted"
def build():
    return str.__new__(Original, Source())
(Original, Replacement, build)
)");
    ASSERT_TRUE(has_native_layout<Tuple>(data));
    StackRoot<TValue<Tuple>> inputs(thread,
                                    TValue<Tuple>::from_value_assumed(data));
    struct Rewrite
    {
        Borrowed<TValue<Tuple>> inputs;
        TValue<String> callback;
        bool done = false;
    } rewrite{inputs.borrow(), interned_string(thread, L"__str__")};
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *code,
           uint32_t offset, const PublishedFrameState &) {
            auto &state = *static_cast<Rewrite *>(opaque);
            if(state.done || code->name.value() != state.callback ||
               offset != bytecode_length(Bytecode::Enter))
                return;
            Tuple *cells = state.inputs.extract();
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                if(slot.load_pointer() == cells->item_unchecked(0).as.ptr)
                {
                    slot.rewrite_pointer(cells->item_unchecked(1).as.ptr);
                    state.done = true;
                }
            });
        },
        &rewrite);
    Value result =
        thread->call_clovervm_function(TValue<Function>::from_value_assumed(
            inputs.extract()->item_unchecked(2)));
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    context.vm().stop_forcing_safepoints();
    ASSERT_TRUE(rewrite.done);
    ASSERT_TRUE(has_native_layout<String>(result));
    EXPECT_EQ(inputs.extract()->item_unchecked(1).get_ptr<ClassObject>(),
              result.get_ptr<String>()->get_shape()->get_class());
}

TEST(Interpreter, str_new_errors_invalidation_and_combined_boundary)
{
    expect_python_error(L"str.__new__(int, 4)\n", L"TypeError",
                        L"str.__new__(int): int is not a subtype of str");
    expect_python_error(L"str.__new__(1, 4)\n", L"TypeError",
                        L"str.__new__(X): X is not a type object (int)");
    expect_python_error(L"str.__new__(None, 4)\n", L"TypeError",
                        L"str.__new__(X): X is not a type object (NoneType)");
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class S(str): pass
class T(S): pass
assert T(7).__class__ is T
def replacement(cls, value="replacement"): return value
S.__new__ = replacement
assert T() == "replacement"
assert T(11) == 11
del S.__new__
assert T(13).__class__ is T
assert T(13) == "13"
class Combined(str):
    def __init__(self): raise AssertionError
for mode in range(4):
    try:
        if mode == 0: S(1, 2)
        elif mode == 1: S(obj="text")
        elif mode == 2: S(b"text", "utf-8")
        else: Combined()
    except TypeError: pass
    else: raise AssertionError
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, float_subclass_numeric_construction_and_attributes)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class F(float): pass
class G(F): pass
class I(int): pass
for cls in (float, F, G):
    assert cls().__class__ is cls
    assert cls() == 0.0
    for value in (0, 1, -1, True, False, 2.5, -0.0, 2**100, I(7), I(2**100)):
        x = cls(value)
        assert x.__class__ is cls
        assert x == float(value)
        if cls is not float:
            x.extra = 42
            assert x.__dict__["extra"] == 42
            y = cls(x)
            assert y.__class__ is cls
            assert y is not x
            assert not hasattr(y, "extra")
        direct = float.__new__(cls, value)
        assert direct.__class__ is cls
        assert direct == x
original = 2.5
assert float(original) is original
x = F(original)
assert float(x).__class__ is float
assert float(x) is not x
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, float_subclass_special_values_and_exact_results)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
import math
class F(float): pass
for value in (0.0, -0.0, 2.5, -2.5, math.inf, -math.inf, math.nan):
    x = F(value)
    assert x.__class__ is F
    assert math.copysign(1.0, x) == math.copysign(1.0, value)
    if math.isnan(value):
        assert math.isnan(x)
        assert math.isnan(float(x))
    else:
        assert float(x) == value
    for result in (float(x), +x, -x, abs(x), x + 0.0, x - 0.0, x * 1.0, x / 1.0):
        assert result.__class__ is float
        assert result is not x
for value in (2.5, F(2.5), 2.5, F(2.5)):
    assert (+value).__class__ is float
    assert abs(value).__class__ is float
class Override(F):
    def __pos__(self): return "positive override"
    def __abs__(self): return "abs override"
assert +Override(1) == "positive override"
assert abs(Override(1)) == "abs override"
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, float_new_class_errors_and_numeric_scope)
{
    expect_python_error(L"float.__new__(int, 4)\n", L"TypeError",
                        L"float.__new__(int): int is not a subtype of float");
    expect_python_error(L"float.__new__(1, 4)\n", L"TypeError",
                        L"float.__new__(X): X is not a type object (int)");
    expect_python_error(L"float.__new__(None, 4)\n", L"TypeError",
                        L"float.__new__(X): X is not a type object (NoneType)");
    expect_python_error(L"class F(float): pass\nF('invalid')\n", L"ValueError",
                        L"could not convert string to float");
    expect_python_error(L"class F(float): pass\nF(2**10000)\n",
                        L"OverflowError", L"int too large to convert to float");
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class F(float): pass
for mode in range(3):
    try:
        if mode == 0: F(1, 2)
        elif mode == 1: F(input=1)
        else: float(None)
    except TypeError:
        pass
    else:
        raise AssertionError
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, float_new_invalidation_and_combined_boundary)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class F(float): pass
class G(F): pass
assert G(7).__class__ is G
def replacement(cls, value=9): return value
F.__new__ = replacement
assert G() == 9
assert G(11) == 11
del F.__new__
value = G(13)
assert value.__class__ is G
assert value == 13.0
class Combined(float):
    def __init__(self): raise AssertionError
try:
    Combined()
except TypeError:
    pass
else:
    raise AssertionError
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, native_layout_new_only_bypasses_default_allocator_selection)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class C(float):
    def __new__(cls, value=7):
        return value
class D(C): pass
assert C() == 7
assert D(value=9) == 9
def replacement(cls):
    return 11
C.__new__ = replacement
assert D() == 11
del C.__new__
value = D()
assert value.__class__ is D
assert value == 0.0
)");
    ASSERT_FALSE(result.is_exception_marker());
}

TEST(Interpreter, native_subclass_storage_uses_compatible_builtin_allocator)
{
    test::FileRunner runner(L"class C(tuple): pass\n"
                            L"value = C()\n"
                            L"assert value.__class__ is C\n"
                            L"assert value == ()\n");
    ASSERT_FALSE(runner.return_value.is_exception_marker());
    expect_python_error(L"class C(list, dict): pass\n", L"TypeError",
                        L"incompatible native instance layouts");
}

TEST(Interpreter, class_assignment_rejects_builtin_and_class_object_receivers)
{
    expect_python_error(L"class F:\n"
                        L"    pass\n"
                        L"a = object()\n"
                        L"a.__class__ = F\n",
                        L"TypeError",
                        L"__class__ assignment only supported for mutable "
                        L"types or ModuleType subclasses");
    expect_python_error(L"a = []\n"
                        L"a.__class__ = list\n",
                        L"TypeError",
                        L"__class__ assignment only supported for mutable "
                        L"types or ModuleType subclasses");
    expect_python_error(L"class F:\n"
                        L"    pass\n"
                        L"F.__class__ = type\n",
                        L"TypeError",
                        L"__class__ assignment only supported for mutable "
                        L"types or ModuleType subclasses");
}

TEST(Interpreter, class_assignment_rejects_instance_module_category_switch)
{
    expect_python_error(L"class F:\n"
                        L"    pass\n"
                        L"f = F()\n"
                        L"f.__class__ = __builtins__.__class__\n",
                        L"TypeError",
                        L"__class__ assignment only supported for mutable "
                        L"types or ModuleType subclasses");
}

TEST(Interpreter, class_assignment_rejects_module_instance_category_switch)
{
    expect_python_error(L"class F:\n"
                        L"    pass\n"
                        L"m = __builtins__\n"
                        L"m.__class__ = F\n",
                        L"TypeError",
                        L"__class__ assignment only supported for mutable "
                        L"types or ModuleType subclasses");
}

TEST(Interpreter, builtin_container_attribute_mappings_preserve_permissions)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
xs = [1]
d = {'x': 7}
ys = (2,)
for obj in (xs, d, ys):
    m = obj.__dict__
    assert len(m) == 0
    try:
        m['x'] = 9
    except TypeError:
        pass
    else:
        raise AssertionError
    try:
        del m['x']
    except TypeError:
        pass
    else:
        raise AssertionError
    try:
        m['__class__']
    except KeyError:
        pass
    else:
        raise AssertionError
assert xs[0] == 1
assert d['x'] == 7
assert ys[0] == 2
)");
    ASSERT_FALSE(result.is_exception_marker())
        << cl_test_string_to_wstring(test::native_exception_message(
               context.thread()->pending_exception_object()));
}

TEST(Interpreter,
     native_subclass_attribute_mappings_are_live_and_isolate_payload)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *classes = context.compile_file(LR"(
class L(list): pass
class T(tuple): pass
class D(dict): pass
class F(float): pass
class S(str): pass
class E(Exception): pass
)");
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(classes)
                     .is_exception_marker());
    auto cls = [&](const wchar_t *name) {
        return load_global_from_module_for_test(
                   context.thread(), classes,
                   interned_string(context.thread(), name))
            .get_ptr<ClassObject>();
    };
    StackRoot<TValue<List>> xs(
        context.thread(),
        context.thread()->make_internal_value<List>(cls(L"L")));
    xs.extract()->append(context.thread(), Value::from_smi(7));
    StackRoot<TValue<Tuple>> ys(
        context.thread(),
        context.thread()->make_internal_value<Tuple>(cls(L"T"), 1));
    ys.extract()->initialize_item_unchecked(context.thread(), 0,
                                            Value::from_smi(8));
    StackRoot<TValue<Dict>> ds(context.thread(),
                               context.thread()->make_internal_value<Dict>(
                                   cls(L"D"), context.thread()));
    ASSERT_FALSE(
        ds.extract()
            ->set_item(context.thread(),
                       interned_string(context.thread(), L"first").raw_value(),
                       Value::from_smi(99))
            .has_exception());
    StackRoot<TValue<Float>> fs(
        context.thread(),
        context.thread()->make_internal_value<Float>(cls(L"F"), 1.5));
    StackRoot<TValue<String>> ss(context.thread(),
                                 context.thread()->make_internal_value<String>(
                                     cls(L"S"), std::wstring(L"payload")));
    StackRoot<TValue<Exception>> e(
        context.thread(),
        make_exception_object_with_arg(context.thread(),
                                       TValue<ClassObject>::from_oop(cls(L"E")),
                                       Value::from_smi(19)));
    CodeObject *checks = context.compile_file(LR"(
class C: pass
c = C()
for obj in (xs, ys, ds, fs, ss, c):
    m = obj.__dict__
    assert len(m) == 0
    m['first'] = 1
    assert obj.first == 1
    obj.second = 2
    assert m['second'] == 2
    assert len(m) == 2
    del m['first']
    try:
        obj.first
    except AttributeError:
        pass
    else:
        raise AssertionError
    del obj.second
    assert len(m) == 0
    m['first'] = 3
    assert obj.first == 3
    assert obj.__dict__['first'] == 3
    assert str(m) == "{'first': 3}"
assert xs[0] == 7
assert ys[0] == 8
assert ds['first'] == 99
assert fs + 0.5 == 2.0
assert ss == 'payload'
m = e.__dict__
assert m['args'] is e.args
assert len(m['args']) == 1
assert m['args'][0] == 19
e.extra = 4
assert m['extra'] == 4
for operation in (0, 1):
    try:
        if operation == 0:
            m['args'] = (20,)
        else:
            del m['args']
    except TypeError:
        pass
    else:
        raise AssertionError
assert len(e.args) == 1
assert e.args[0] == 19
)");
    store_global_to_module_for_test(context, checks, L"xs", xs.value());
    store_global_to_module_for_test(context, checks, L"ys", ys.value());
    store_global_to_module_for_test(context, checks, L"ds", ds.value());
    store_global_to_module_for_test(context, checks, L"fs", fs.value());
    store_global_to_module_for_test(context, checks, L"ss", ss.value());
    store_global_to_module_for_test(context, checks, L"e", e.value());
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(checks)
                     .is_exception_marker())
        << cl_test_string_to_wstring(test::native_exception_message(
               context.thread()->pending_exception_object()));
}

TEST(Interpreter, builtin_type_classes_are_vm_roots_and_builtins)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    struct ExpectedBuiltinType
    {
        NativeLayoutId native_layout_id;
        const wchar_t *name;
    };

    constexpr ExpectedBuiltinType expected_types[] = {
        {NativeLayoutId::BigInt, L"int"},
        {NativeLayoutId::ClassObject, L"type"},
        {NativeLayoutId::String, L"str"},
        {NativeLayoutId::List, L"list"},
        {NativeLayoutId::Tuple, L"tuple"},
        {NativeLayoutId::Dict, L"dict"},
        {NativeLayoutId::SlotDict, L"slotdict"},
        {NativeLayoutId::Float, L"float"},
        {NativeLayoutId::Function, L"function"},
        {NativeLayoutId::CodeObject, L"code"},
        {NativeLayoutId::RangeIterator, L"range_iterator"},
        {NativeLayoutId::TupleIterator, L"tuple_iterator"},
        {NativeLayoutId::ListIterator, L"list_iterator"},
        {NativeLayoutId::Instance, L"object"},
    };

    ModuleObject *builtins =
        test_context.vm().global_builtins_module().extract();
    ClassObject *type_class = test_context.vm().type_class();
    ASSERT_NE(nullptr, type_class);

    for(const ExpectedBuiltinType &expected: expected_types)
    {
        ClassObject *cls = test_context.vm().class_for_native_layout(
            expected.native_layout_id);
        ASSERT_NE(nullptr, cls);
        EXPECT_EQ(type_class, cls->get_shape()->get_class());
        EXPECT_TRUE(heap_ptr_is_immortal(cls));
        EXPECT_TRUE(cls->get_shape()->has_flag(ShapeFlag::IsClassObject));
        EXPECT_TRUE(cls->get_shape()->has_flag(ShapeFlag::IsImmutable));
        EXPECT_EQ(Value::not_present(),
                  cls->get_own_property(
                      test_context.vm().get_or_create_interned_string_value(
                          L"__class__")));

        TValue<String> name =
            test_context.vm().get_or_create_interned_string_value(
                expected.name);
        EXPECT_EQ(name, cls->get_name());
        EXPECT_EQ(test_context.vm().str_class(),
                  name.extract()->get_shape()->get_class());
        EXPECT_EQ(test_context.vm().str_instance_root_shape(),
                  name.extract()
                      ->get_shape()
                      ->get_class()
                      ->get_instance_root_shape());

        TValue<String> dunder_bases_name =
            test_context.vm().get_or_create_interned_string_value(L"__bases__");
        TValue<String> dunder_mro_name =
            test_context.vm().get_or_create_interned_string_value(L"__mro__");
        Value bases_value = cls->get_own_property(dunder_bases_name);
        Value mro_value = cls->get_own_property(dunder_mro_name);
        ASSERT_TRUE(has_native_layout<Tuple>(bases_value));
        ASSERT_TRUE(has_native_layout<Tuple>(mro_value));
        EXPECT_EQ(test_context.vm().tuple_class(),
                  bases_value.get_ptr<Object>()->get_shape()->get_class());
        EXPECT_EQ(test_context.vm().tuple_class(),
                  mro_value.get_ptr<Object>()->get_shape()->get_class());
        Tuple *bases = bases_value.get_ptr<Tuple>();
        Tuple *mro = mro_value.get_ptr<Tuple>();
        if(expected.native_layout_id == NativeLayoutId::Instance)
        {
            EXPECT_EQ(0u, bases->size());
            ASSERT_EQ(1u, mro->size());
            EXPECT_EQ(Value::from_oop(cls), mro->item_unchecked(0));
        }
        else
        {
            ASSERT_EQ(1u, bases->size());
            EXPECT_EQ(Value::from_oop(test_context.vm().object_class()),
                      bases->item_unchecked(0));
            ASSERT_EQ(2u, mro->size());
            EXPECT_EQ(Value::from_oop(cls), mro->item_unchecked(0));
            EXPECT_EQ(Value::from_oop(test_context.vm().object_class()),
                      mro->item_unchecked(1));
        }

        if(expected.native_layout_id == NativeLayoutId::CodeObject ||
           expected.native_layout_id == NativeLayoutId::Function ||
           expected.native_layout_id == NativeLayoutId::SlotDict ||
           expected.native_layout_id == NativeLayoutId::RangeIterator ||
           expected.native_layout_id == NativeLayoutId::TupleIterator ||
           expected.native_layout_id == NativeLayoutId::ListIterator)
        {
            EXPECT_EQ(Value::not_present(), builtins->get_own_property(name));
        }
        else
        {
            EXPECT_EQ(Value::from_oop(cls), builtins->get_own_property(name));
        }
    }

    TValue<String> post_bootstrap_name =
        test_context.vm().get_or_create_interned_string_value(
            L"post_bootstrap_name");
    EXPECT_EQ(test_context.vm().str_class(),
              post_bootstrap_name.extract()->get_shape()->get_class());
    EXPECT_EQ(test_context.vm().str_instance_root_shape(),
              post_bootstrap_name.extract()
                  ->get_shape()
                  ->get_class()
                  ->get_instance_root_shape());

    EXPECT_EQ(Value::not_present(),
              type_class->get_own_property(
                  test_context.vm().get_or_create_interned_string_value(
                      L"__class__")));

    ClassObject *str_class = test_context.vm().str_class();
    TValue<String> dunder_str_name =
        test_context.vm().get_or_create_interned_string_value(L"__str__");
    TValue<String> dunder_add_name =
        test_context.vm().get_or_create_interned_string_value(L"__add__");
    TValue<String> dunder_doc_name =
        test_context.vm().get_or_create_interned_string_value(L"__doc__");
    // The immortal class must retain its collectible methods.
    ASSERT_TRUE(test_context.collect_at_safepoint());
    Value str_method = str_class->get_own_property(dunder_str_name);
    Value add_method = str_class->get_own_property(dunder_add_name);
    ASSERT_TRUE(has_native_layout<Function>(str_method));
    ASSERT_TRUE(has_native_layout<Function>(add_method));
    Optional<TValue<String>> str_docstring =
        native_cast<Function>(str_method)->docstring.value();
    Optional<TValue<String>> add_docstring =
        native_cast<Function>(add_method)->docstring.value();
    ASSERT_TRUE(str_docstring.has_value());
    ASSERT_TRUE(add_docstring.has_value());
    EXPECT_EQ(test_context.vm().get_or_create_interned_string_value(
                  L"Return str(self)."),
              str_docstring.value());
    EXPECT_EQ(test_context.vm().get_or_create_interned_string_value(
                  L"Return self + value."),
              add_docstring.value());
    EXPECT_EQ(str_docstring.value().raw_value(),
              load_attr(test_context.thread(), str_method, dunder_doc_name));
    EXPECT_EQ(add_docstring.value().raw_value(),
              load_attr(test_context.thread(), add_method, dunder_doc_name));
    EXPECT_FALSE(str_class
                     ->set_own_property(test_context.thread(), dunder_str_name,
                                        Value::from_smi(99))
                     .value());
}

TEST(Interpreter, float_objects_have_builtin_class_and_string_methods)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    StackRoot<TValue<Float>> receiver(
        test_context.thread(),
        test_context.thread()->make_object_value<Float>(1.5));
    Value value = receiver.raw_value();
    ASSERT_TRUE(has_native_layout<Float>(value));
    EXPECT_EQ(NativeLayoutId::Float,
              value.get_ptr<Object>()->native_layout_id());
    EXPECT_EQ(test_context.vm().float_class(),
              value.get_ptr<Object>()->get_shape()->get_class());

    TValue<String> dunder_str_name =
        test_context.vm().get_or_create_interned_string_value(L"__str__");
    TValue<String> dunder_repr_name =
        test_context.vm().get_or_create_interned_string_value(L"__repr__");
    TValue<String> dunder_eq_name =
        test_context.vm().get_or_create_interned_string_value(L"__eq__");
    TValue<String> dunder_ne_name =
        test_context.vm().get_or_create_interned_string_value(L"__ne__");
    TValue<String> dunder_add_name =
        test_context.vm().get_or_create_interned_string_value(L"__add__");
    TValue<String> dunder_radd_name =
        test_context.vm().get_or_create_interned_string_value(L"__radd__");
    TValue<String> dunder_sub_name =
        test_context.vm().get_or_create_interned_string_value(L"__sub__");
    TValue<String> dunder_rsub_name =
        test_context.vm().get_or_create_interned_string_value(L"__rsub__");
    TValue<String> dunder_mul_name =
        test_context.vm().get_or_create_interned_string_value(L"__mul__");
    TValue<String> dunder_rmul_name =
        test_context.vm().get_or_create_interned_string_value(L"__rmul__");
    TValue<String> dunder_truediv_name =
        test_context.vm().get_or_create_interned_string_value(L"__truediv__");
    TValue<String> dunder_rtruediv_name =
        test_context.vm().get_or_create_interned_string_value(L"__rtruediv__");
    TValue<String> dunder_floordiv_name =
        test_context.vm().get_or_create_interned_string_value(L"__floordiv__");
    TValue<String> dunder_rfloordiv_name =
        test_context.vm().get_or_create_interned_string_value(L"__rfloordiv__");
    TValue<String> dunder_mod_name =
        test_context.vm().get_or_create_interned_string_value(L"__mod__");
    TValue<String> dunder_rmod_name =
        test_context.vm().get_or_create_interned_string_value(L"__rmod__");
    TValue<String> dunder_lt_name =
        test_context.vm().get_or_create_interned_string_value(L"__lt__");
    TValue<String> dunder_le_name =
        test_context.vm().get_or_create_interned_string_value(L"__le__");
    TValue<String> dunder_gt_name =
        test_context.vm().get_or_create_interned_string_value(L"__gt__");
    TValue<String> dunder_ge_name =
        test_context.vm().get_or_create_interned_string_value(L"__ge__");

    Value str_result = test_context.thread()->call_clovervm_method(
        receiver.raw_value(), dunder_str_name);
    ASSERT_TRUE(has_native_layout<String>(str_result));
    EXPECT_TRUE(string_eq(
        TValue<String>::from_value_unchecked(str_result),
        test_context.vm().get_or_create_interned_string_value(L"1.5")));

    Value repr_result = test_context.thread()->call_clovervm_method(
        receiver.raw_value(), dunder_repr_name);
    ASSERT_TRUE(has_native_layout<String>(repr_result));
    EXPECT_TRUE(string_eq(
        TValue<String>::from_value_unchecked(repr_result),
        test_context.vm().get_or_create_interned_string_value(L"1.5")));

    auto expect_float_method_result = [&](TValue<String> name, Value argument,
                                          double expected) {
        Value result = test_context.thread()->call_clovervm_method(
            receiver.raw_value(), name, argument);
        ASSERT_TRUE(has_native_layout<Float>(result));
        EXPECT_DOUBLE_EQ(expected, result.get_ptr<Float>()->value());
    };

    Value equal_float = test_context.thread()->call_clovervm_method(
        receiver.raw_value(), dunder_eq_name,
        test_context.thread()->make_object_value<Float>(1.5).raw_value());
    EXPECT_EQ(Value::True(), equal_float);
    StackRoot<TValue<Float>> one_receiver(
        test_context.thread(),
        test_context.thread()->make_object_value<Float>(1.0));
    EXPECT_EQ(Value::True(), test_context.thread()->call_clovervm_method(
                                 one_receiver.raw_value(), dunder_eq_name,
                                 Value::from_smi(1)));
    EXPECT_EQ(Value::True(),
              test_context.thread()->call_clovervm_method(
                  one_receiver.raw_value(), dunder_eq_name, Value::True()));
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_eq_name, Value::None()));
    EXPECT_EQ(Value::False(), test_context.thread()->call_clovervm_method(
                                  one_receiver.raw_value(), dunder_ne_name,
                                  Value::from_smi(1)));
    EXPECT_EQ(Value::True(), test_context.thread()->call_clovervm_method(
                                 one_receiver.raw_value(), dunder_ne_name,
                                 Value::from_smi(2)));
    EXPECT_EQ(Value::False(),
              test_context.thread()->call_clovervm_method(
                  one_receiver.raw_value(), dunder_ne_name, Value::True()));
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_ne_name, Value::None()));
    expect_float_method_result(dunder_add_name, Value::from_smi(2), 3.5);
    expect_float_method_result(dunder_add_name, Value::True(), 2.5);
    expect_float_method_result(dunder_radd_name, Value::from_smi(2), 3.5);
    expect_float_method_result(dunder_sub_name, Value::from_smi(2), -0.5);
    expect_float_method_result(dunder_rsub_name, Value::from_smi(2), 0.5);
    expect_float_method_result(dunder_mul_name, Value::from_smi(2), 3.0);
    expect_float_method_result(dunder_rmul_name, Value::from_smi(2), 3.0);
    expect_float_method_result(dunder_truediv_name, Value::from_smi(2), 0.75);
    expect_float_method_result(dunder_rtruediv_name, Value::from_smi(3), 2.0);
    expect_float_method_result(dunder_floordiv_name, Value::from_smi(1), 1.0);
    expect_float_method_result(dunder_rfloordiv_name, Value::from_smi(5), 3.0);
    expect_float_method_result(dunder_mod_name, Value::from_smi(1), 0.5);
    expect_float_method_result(dunder_rmod_name, Value::from_smi(5), 0.5);
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_add_name, Value::None()));
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_truediv_name, Value::None()));
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_floordiv_name, Value::None()));
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_mod_name, Value::None()));
    EXPECT_EQ(Value::True(), test_context.thread()->call_clovervm_method(
                                 one_receiver.raw_value(), dunder_lt_name,
                                 Value::from_smi(2)));
    EXPECT_EQ(Value::False(),
              test_context.thread()->call_clovervm_method(
                  one_receiver.raw_value(), dunder_lt_name, Value::True()));
    EXPECT_EQ(Value::True(), test_context.thread()->call_clovervm_method(
                                 one_receiver.raw_value(), dunder_le_name,
                                 Value::from_smi(1)));
    EXPECT_EQ(Value::False(), test_context.thread()->call_clovervm_method(
                                  one_receiver.raw_value(), dunder_le_name,
                                  Value::from_smi(0)));
    EXPECT_EQ(Value::True(), test_context.thread()->call_clovervm_method(
                                 one_receiver.raw_value(), dunder_gt_name,
                                 Value::from_smi(0)));
    EXPECT_EQ(Value::False(), test_context.thread()->call_clovervm_method(
                                  one_receiver.raw_value(), dunder_gt_name,
                                  Value::from_smi(1)));
    EXPECT_EQ(Value::True(),
              test_context.thread()->call_clovervm_method(
                  one_receiver.raw_value(), dunder_ge_name, Value::True()));
    EXPECT_EQ(Value::False(), test_context.thread()->call_clovervm_method(
                                  one_receiver.raw_value(), dunder_ge_name,
                                  Value::from_smi(2)));
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_lt_name, Value::None()));
    EXPECT_EQ(Value::NotImplemented(),
              test_context.thread()->call_clovervm_method(
                  receiver.raw_value(), dunder_ge_name, Value::None()));
}

TEST(Interpreter, float_string_methods_format_special_values)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    TValue<String> dunder_str_name =
        test_context.vm().get_or_create_interned_string_value(L"__str__");
    TValue<String> dunder_repr_name =
        test_context.vm().get_or_create_interned_string_value(L"__repr__");

    auto expect_method_result = [&](double value, TValue<String> method_name,
                                    const wchar_t *expected) {
        Value float_value =
            test_context.thread()->make_object_value<Float>(value).raw_value();
        Value result = test_context.thread()->call_clovervm_method(float_value,
                                                                   method_name);
        ASSERT_TRUE(has_native_layout<String>(result));
        EXPECT_STREQ(expected, string_as_wchar_t(
                                   TValue<String>::from_value_assumed(result)));
    };

    expect_method_result(-0.0, dunder_str_name, L"-0.0");
    expect_method_result(std::numeric_limits<double>::infinity(),
                         dunder_str_name, L"inf");
    expect_method_result(-std::numeric_limits<double>::infinity(),
                         dunder_str_name, L"-inf");
    expect_method_result(std::numeric_limits<double>::quiet_NaN(),
                         dunder_repr_name, L"nan");
}

static Value run_exhausted_for_iter(test::VmTestContext &test_context,
                                    Bytecode opcode, uint32_t padding)
{
    TValue<String> name = test_context.vm().get_or_create_interned_string_value(
        L"<exhausted-for-iter-test>");
    CodeObjectBuilder builder(
        &test_context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(test_context.make_test_module_object(
            name, test_context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    JumpTarget exhausted_target(&builder);

    if(opcode == Bytecode::ForIter)
    {
        CodeObjectBuilder::TemporaryReg iterator_reg(builder, padding + 1);
        RangeIterator *iterator =
            test_context.thread()->make_object_raw<RangeIterator>(
                TValue<SMI>::from_smi(8), TValue<SMI>::from_smi(9),
                TValue<SMI>::from_smi(1));
        uint32_t iterator_idx =
            builder.allocate_constant(Value::from_oop(iterator)).value();
        builder.emit_lda_constant(0, iterator_idx).value();
        builder.emit_star(0, iterator_reg[padding]).value();
        JumpTarget premature(&builder);
        JumpTarget yielded(&builder);
        builder.emit_for_iter(0, iterator_reg[padding], premature).value();
        builder.emit_jump_if_equal_smi(0, 8, yielded).value();
        premature.resolve().value();
        builder.emit_lda_false(0).value();
        builder.emit_return(0).value();
        yielded.resolve().value();
        builder.emit_lda_smi(0, 42).value();
        builder.emit_for_iter(0, iterator_reg[padding], exhausted_target)
            .value();
    }
    else
    {
        assert(opcode == Bytecode::ForIterRange1 ||
               opcode == Bytecode::ForIterRangeStep);
        uint32_t n_range_regs = opcode == Bytecode::ForIterRange1 ? 2u : 3u;
        CodeObjectBuilder::TemporaryReg range_regs(builder,
                                                   padding + n_range_regs);
        builder.emit_lda_smi(0, 0).value();
        builder.emit_star(0, range_regs[padding + 0]).value();
        builder.emit_lda_smi(0, 0).value();
        builder.emit_star(0, range_regs[padding + 1]).value();
        if(opcode == Bytecode::ForIterRangeStep)
        {
            builder.emit_lda_smi(0, 1).value();
            builder.emit_star(0, range_regs[padding + 2]).value();
        }
        builder.emit_lda_smi(0, 42).value();
        builder
            .emit_for_iter_range(0, opcode, range_regs[padding + 0],
                                 exhausted_target)
            .value();
    }

    exhausted_target.resolve().value();
    builder.emit_return(0).value();
    return test_context.thread()->run_clovervm_code_object(
        builder.finalize().value());
}

TEST(Interpreter, exhausted_for_iter_opcodes_set_accumulator_to_none)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());

    for(Bytecode opcode: {Bytecode::ForIter, Bytecode::ForIterRange1,
                          Bytecode::ForIterRangeStep})
        for(uint32_t padding: {0u, 128u, 32768u})
        {
            SCOPED_TRACE(bytecode_name(opcode));
            SCOPED_TRACE(padding);
            EXPECT_EQ(Value::None(),
                      run_exhausted_for_iter(test_context, opcode, padding));
        }
}

TEST(Interpreter, negative_immediate_arithmetic_promotes_on_smi_overflow)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(L"<smi-overflow>");
    StackRoot<TValue<ModuleObject>> module(
        context.thread(),
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())));
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    // The frontend currently emits register operands for negative literals.
    const struct
    {
        Bytecode opcode;
        int64_t lhs;
        int8_t rhs;
        int64_t expected;
    } cases[] = {
        {Bytecode::AddSmi, value_smi_min, -1, value_smi_min - 1},
        {Bytecode::InPlaceAddSmi, value_smi_min, -1, value_smi_min - 1},
        {Bytecode::SubSmi, value_smi_max, -2, value_smi_max + 2},
        {Bytecode::InPlaceSubSmi, value_smi_max, -2, value_smi_max + 2},
        {Bytecode::FloorDivSmi, value_smi_min, -1, -value_smi_min},
        {Bytecode::InPlaceFloorDivSmi, value_smi_min, -1, -value_smi_min},
    };
    for(const auto &test_case: cases)
    {
        SCOPED_TRACE(static_cast<int>(test_case.opcode));
        CodeObjectBuilder builder(&context.vm(), nullptr, module.value(),
                                  nullptr, name);
        uint32_t constant =
            builder.allocate_constant(Value::from_smi(test_case.lhs)).value();
        builder.emit_lda_constant(0, constant).value();
        builder.emit_operator_smi(0, test_case.opcode, test_case.rhs).value();
        builder.emit_return(0).value();
        Value result = context.thread()->run_clovervm_code_object(
            builder.finalize().value());
        ASSERT_TRUE(has_native_layout<BigInt>(result));
        EXPECT_EQ(
            test_case.expected,
            bigint_to_int64(context.thread(), result.get_ptr<BigInt>()->view())
                .value());
    }
}

TEST(Interpreter, for_iter_exhausts_when_step_overshoots_smi_range)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(L"<range-overflow>");
    StackRoot<TValue<ModuleObject>> module(
        context.thread(),
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())));
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    for(int64_t step: {2, -2})
    {
        SCOPED_TRACE(step);
        int64_t stop = step > 0 ? value_smi_max : value_smi_min;
        int64_t start = stop - step / 2;
        CodeObjectBuilder builder(&context.vm(), nullptr, module.value(),
                                  nullptr, name);
        JumpTarget premature(&builder);
        JumpTarget exhausted(&builder);
        {
            CodeObjectBuilder::TemporaryReg reg(builder);
            auto *iterator = context.thread()->make_object_raw<RangeIterator>(
                TValue<SMI>::from_smi(start), TValue<SMI>::from_smi(stop),
                TValue<SMI>::from_smi(step));
            uint32_t constant =
                builder.allocate_constant(Value::from_oop(iterator)).value();
            builder.emit_lda_constant(0, constant).value();
            builder.emit_star(0, reg[0]).value();
            builder.emit_for_iter(0, reg[0], premature).value();
            builder.emit_for_iter(0, reg[0], exhausted).value();
        }
        exhausted.resolve().value();
        builder.emit_return(0).value();
        premature.resolve().value();
        builder.emit_lda_smi(0, 0).value();
        builder.emit_return(0).value();

        EXPECT_EQ(Value::None(), context.thread()->run_clovervm_code_object(
                                     builder.finalize().value()));
    }
}

TEST(Interpreter, direct_range_for_loop_reports_integer_argument_errors)
{
    expect_python_error(L"for x in range('bad'):\n"
                        L"    0\n",
                        L"TypeError", L"range() arguments must be integers");
}

TEST(Interpreter, direct_range_for_loop_reports_zero_step_errors)
{
    expect_python_error(L"for x in range(1, 4, 0):\n"
                        L"    0\n",
                        L"ValueError", L"range() arg 3 must not be zero");
}

TEST(Interpreter, global_delete_does_not_delete_builtin_fallback)
{
    expect_python_error(L"range\n"
                        L"del range\n",
                        L"NameError", L"name 'range' is not defined");
}

TEST(Interpreter, range_builtin_requires_integer_argument)
{
    expect_python_error(L"range('bad')\n", L"TypeError",
                        L"range() arguments must be integers");
    expect_python_error(L"range(1, 'bad')\n", L"TypeError",
                        L"range() arguments must be integers");
    expect_python_error(L"range(1, 2, 'bad')\n", L"TypeError",
                        L"range() arguments must be integers");
}

TEST(Interpreter, range_integer_argument_error_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    range('bad')\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"TypeError", L"range() arguments must be integers");
}

TEST(Interpreter, range_builtin_rejects_zero_step)
{
    expect_python_error(L"range(1, 2, 0)\n", L"ValueError",
                        L"range() arg 3 must not be zero");
}

TEST(Interpreter, range_zero_step_error_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    range(1, 2, 0)\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"ValueError", L"range() arg 3 must not be zero");
}

TEST(Interpreter, range_builtin_rejects_wrong_arity_at_function_boundary)
{
    expect_python_error(L"range()\n", L"TypeError",
                        L"wrong number of arguments");
    expect_python_error(L"range(1, 2, 3, 4)\n", L"TypeError",
                        L"wrong number of arguments");
}

TEST(Interpreter, python_defined_next_builtin_rejects_multiple_defaults)
{
    expect_python_error(L"next(iter(()), 42, 43)\n", L"TypeError", L"");
}

TEST(Interpreter, list_iterator_stays_exhausted_after_append)
{
    test::VmTestContext test_context;
    Value result =
        test_context.run_file(L"items = []\n"
                              L"iterator = iter(items)\n"
                              L"assert next(iterator, None) is None\n"
                              L"items.append(1)\n"
                              L"assert next(iterator, None) is None\n"
                              L"assert next(iterator, None) is None\n"
                              L"items = [1]\n"
                              L"iterator = iter(items)\n"
                              L"assert next(iterator) == 1\n"
                              L"items.append(2)\n"
                              L"assert next(iterator) == 2\n"
                              L"assert next(iterator, None) is None\n"
                              L"items.append(3)\n"
                              L"assert next(iterator, None) is None\n"
                              L"assert iter(iterator) is iterator\n"
                              L"for item in iterator:\n"
                              L"    assert False\n"
                              L"None\n");
    EXPECT_EQ(Value::None(), result);
}

TEST(Interpreter, list_iterator_stays_exhausted_after_shrink_and_regrow)
{
    test::VmTestContext test_context;
    Value result =
        test_context.run_file(L"items = [1, 2]\n"
                              L"iterator = iter(items)\n"
                              L"assert next(iterator) == 1\n"
                              L"items.clear()\n"
                              L"assert next(iterator, None) is None\n"
                              L"items.append(3)\n"
                              L"items.append(4)\n"
                              L"assert next(iterator, None) is None\n"
                              L"try:\n"
                              L"    iterator.__next__()\n"
                              L"except StopIteration:\n"
                              L"    pass\n"
                              L"else:\n"
                              L"    assert False\n"
                              L"None\n");
    EXPECT_EQ(Value::None(), result);
}

TEST(Interpreter, python_defined_len_builtin_missing_method_error)
{
    expect_python_error(L"len(1)\n", L"TypeError", L"object has no len()");
}

TEST(Interpreter, python_defined_hash_builtin_matches_runtime_string_hash)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation(test_context.thread());
    StackRoot<TValue<String>> abc(
        test_context.thread(),
        test_context.thread()->make_object_value<String>(L"abc"));
    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    // Compute the managed result first so the fixture must survive collection,
    // regardless of the compiler's function-argument evaluation order.
    Value actual = test_context.run_file(L"hash('abc')\n");
    ASSERT_TRUE(actual.is_smi());
    EXPECT_EQ(string_hash_normalized(abc.value()).raw_value(), actual);
}

TEST(Interpreter, python_defined_hash_builtin_rejects_non_integer_hash_result)
{
    expect_python_error(L"class C:\n"
                        L"    def __hash__(self):\n"
                        L"        return 'hello'\n"
                        L"hash(C())\n",
                        L"TypeError",
                        L"__hash__ method should return an integer");
}

TEST(Interpreter, python_defined_hash_builtin_propagates_dunder_hash_exception)
{
    expect_python_error(L"class C:\n"
                        L"    def __hash__(self):\n"
                        L"        raise ValueError\n"
                        L"hash(C())\n",
                        L"ValueError", L"");
}

TEST(Interpreter, python_defined_hash_builtin_missing_method_error)
{
    expect_python_error(L"class C:\n"
                        L"    pass\n"
                        L"hash(C())\n",
                        L"TypeError", L"object is unhashable");
}

TEST(Interpreter, interactive_expression_returns_value)
{
    test::VmTestContext test_context;

    CodeObject *code_obj = test_context.thread()
                               ->compile(L"1 + 2\n", StartRule::Interactive)
                               .value();
    Value result = test_context.thread()->run_clovervm_code_object(code_obj);

    EXPECT_EQ(Value::from_smi(3), result);
}

TEST(Interpreter, interactive_assignment_returns_none_and_persists_scope)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope active_thread(test_context.thread());
    TValue<String> module_name =
        test_context.vm().get_or_create_interned_string_value(L"<interactive>");
    StackRoot<TValue<ModuleObject>> module(
        test_context.thread(),
        TValue<ModuleObject>::from_oop(test_context.make_test_module_object(
            module_name,
            test_context.vm().global_builtins_module().raw_value())));
    test_context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    CodeObject *assignment =
        test_context.thread()
            ->compile_in_module(L"x = 4\n", StartRule::Interactive,
                                module.extract(),
                                LanguageMode::StandardsCompliant)
            .value();
    EXPECT_EQ(Value::None(),
              test_context.thread()->run_clovervm_code_object(assignment));

    CodeObject *expression =
        test_context.thread()
            ->compile_in_module(L"x + 1\n", StartRule::Interactive,
                                module.extract(),
                                LanguageMode::StandardsCompliant)
            .value();
    EXPECT_EQ(Value::from_smi(5),
              test_context.thread()->run_clovervm_code_object(expression));
}

TEST(Interpreter, python_defined_min_and_max_builtins_report_empty_input)
{
    expect_python_error(L"min()\n", L"TypeError",
                        L"min expected at least 1 argument, got 0");
    expect_python_error(L"max()\n", L"TypeError",
                        L"max expected at least 1 argument, got 0");
    expect_python_error(L"min(())\n", L"ValueError",
                        L"min() iterable argument is empty");
    expect_python_error(L"max([])\n", L"ValueError",
                        L"max() iterable argument is empty");
}

TEST(Interpreter, python_defined_iter_and_next_builtin_missing_method_errors)
{
    expect_python_error(L"iter(1)\n", L"TypeError", L"object is not iterable");
    expect_python_error(L"next(1)\n", L"TypeError",
                        L"object is not an iterator");
}

TEST(Interpreter, for_loop_rejects_non_iterable)
{
    expect_python_error(L"for x in 1:\n"
                        L"    x\n",
                        L"TypeError", L"object is not iterable");
}

TEST(Interpreter, for_loop_non_iterable_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    for x in 1:\n"
                        L"        x\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"TypeError", L"object is not iterable");
}

TEST(Interpreter, generic_for_loop_discards_stop_iteration_value)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *code_obj =
        test_context.compile_file(L"class Iterator:\n"
                                  L"    def __iter__(self):\n"
                                  L"        return self\n"
                                  L"    def __next__(self):\n"
                                  L"        native_stop()\n"
                                  L"result = 0\n"
                                  L"for x in Iterator():\n"
                                  L"    result = 99\n"
                                  L"else:\n"
                                  L"    result = 7\n"
                                  L"result\n");

    store_global_to_module_for_test(
        test_context, code_obj, L"native_stop",
        make_intrinsic_function(&test_context.vm(),
                                native_stop_iteration_with_value));

    Value actual = test_context.thread()->run_clovervm_code_object(code_obj);
    EXPECT_EQ(Value::from_smi(7), actual);
    EXPECT_FALSE(test_context.thread()->has_pending_exception());
}

TEST(Interpreter, generic_for_loop_propagates_non_stop_iteration)
{
    expect_python_error(L"class Iterator:\n"
                        L"    def __iter__(self):\n"
                        L"        return self\n"
                        L"    def __next__(self):\n"
                        L"        raise ValueError\n"
                        L"for x in Iterator():\n"
                        L"    x\n",
                        L"ValueError", L"");
}

TEST(Interpreter, with_statement_reraises_when_exit_returns_false)
{
    expect_python_error(L"class Manager:\n"
                        L"    def __enter__(self):\n"
                        L"        return self\n"
                        L"    def __exit__(self, typ, exc, tb):\n"
                        L"        return False\n"
                        L"with Manager():\n"
                        L"    raise ValueError\n",
                        L"ValueError", L"");
}

TEST(Interpreter, left_shift_negative_count)
{
    expect_python_error(L"a = 1\n"
                        L"b = -1\n"
                        L"a << b\n",
                        L"ValueError", L"negative shift count");
}

TEST(Interpreter, right_shift_negative_count)
{
    expect_python_error(L"a = 8\n"
                        L"b = -1\n"
                        L"a >> b\n",
                        L"ValueError", L"negative shift count");
}

TEST(Interpreter, negative_shift_count_unwinds_nested_frames)
{
    expect_python_error(L"def fail():\n"
                        L"    1 << -1\n"
                        L"    return 99\n"
                        L"fail()\n",
                        L"ValueError", L"negative shift count");
}

TEST(Interpreter, shift_reports_unsupported_operands)
{
    expect_python_error(L"\"a\" << 1\n", L"TypeError",
                        L"unsupported operand type(s) for shift");
    expect_python_error(L"1 >> \"a\"\n", L"TypeError",
                        L"unsupported operand type(s) for shift");
}

TEST(Interpreter, negate_overflow)
{
    Value expected = Value::from_smi(kMinSmi);
    test::FileRunner file_runner(L"-288230376151711743 - 1\n");
    Value actual = file_runner.return_value;
    EXPECT_EQ(expected, actual);

    test::VmTestContext context;
    Value promoted = context.run_file(L"x = -288230376151711743 - 1\n"
                                      L"-x\n");
    ASSERT_TRUE(has_native_layout<BigInt>(promoted));
    expect_string_value(context.run_file(L"x = -288230376151711743 - 1\n"
                                         L"str(-x)\n"),
                        L"288230376151711744");
}

TEST(Interpreter, prohibited_builtin_subclass_bases)
{
    expect_python_error(L"class C(bool):\n    pass\n", L"TypeError",
                        L"type is not an acceptable base type");
    expect_python_error(L"class C(int, bool):\n    pass\n", L"TypeError",
                        L"type is not an acceptable base type");
    expect_python_error(L"class C(slice):\n    pass\n", L"TypeError",
                        L"type is not an acceptable base type");
}

TEST(Interpreter, builtin_implementations_share_an_unpublished_private_module)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    ModuleObject *public_module =
        context.vm().global_builtins_module().extract();
    Value len_function = public_module->get_own_property(
        interned_string(context.thread(), L"len"));
    ASSERT_TRUE(has_native_layout<Function>(len_function));
    ModuleObject *implementation = len_function.get_ptr<Function>()
                                       ->code_object.extract()
                                       ->get_defining_module()
                                       .extract();
    ASSERT_NE(public_module, implementation);
    Value fallback = implementation->get_builtins_binding();
    ASSERT_TRUE(has_native_layout<Dict>(fallback));
    EXPECT_EQ(0u, fallback.get_ptr<Dict>()->size());
    for(const wchar_t *name:
        {L"list", L"tuple", L"dict", L"int", L"str", L"isinstance",
         L"TypeError", L"ValueError", L"StopIteration", L"NotImplemented",
         L"len", L"iter", L"hasattr", L"sorted", L"min", L"max"})
    {
        EXPECT_EQ(public_module->get_own_property(
                      interned_string(context.thread(), name)),
                  implementation->get_own_property(
                      interned_string(context.thread(), name)));
    }
    for(ClassObject *cls:
        {context.vm().list_class(), context.vm().tuple_class(),
         context.vm().dict_class()})
    {
        const wchar_t *name =
            cls == context.vm().dict_class() ? L"update" : L"count";
        Value method =
            cls->get_own_property(interned_string(context.thread(), name));
        ASSERT_TRUE(has_native_layout<Function>(method));
        EXPECT_EQ(implementation, method.get_ptr<Function>()
                                      ->code_object.extract()
                                      ->get_defining_module()
                                      .extract());
    }
    EXPECT_EQ(implementation, context.vm()
                                  .membership_iter_fallback_function()
                                  .extract()
                                  ->code_object.extract()
                                  ->get_defining_module()
                                  .extract());
    for(const wchar_t *name:
        {L"_clover_builtin_getattr", L"_clover_builtin_read_attr",
         L"_clover_builtin_dir", L"_clover_dict_allocate", L"_clover_dict_next",
         L"_clover_dict_new", L"_clover_dict_update", L"_clover_min_max",
         L"_clover_selection_keywords", L"_clover_list_eq", L"_clover_tuple_eq",
         L"_clover_iter_membership_fallback"})
    {
        EXPECT_TRUE(
            public_module
                ->get_own_property(interned_string(context.thread(), name))
                .is_not_present());
        EXPECT_FALSE(
            implementation
                ->get_own_property(interned_string(context.thread(), name))
                .is_not_present());
    }
    Value result =
        context.run_file(L"import sys\n"
                         L"assert '_clover_builtin_impl' not in sys.modules\n"
                         L"try:\n"
                         L"    import _clover_builtin_impl\n"
                         L"except ModuleNotFoundError:\n"
                         L"    pass\n"
                         L"else:\n"
                         L"    assert False\n"
                         L"marker = 81\n"
                         L"assert globals()['marker'] == 81\n"
                         L"assert locals()['marker'] == 81\n"
                         L"True\n");
    EXPECT_EQ(Value::True(), result);
}

TEST(Interpreter,
     private_builtin_globals_do_not_fall_back_after_a_warmed_seed_is_removed)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Value function =
        context.vm().global_builtins_module().extract()->get_own_property(
            interned_string(context.thread(), L"len"));
    StackRoot<TValue<ModuleObject>> implementation(context.thread(),
                                                   function.get_ptr<Function>()
                                                       ->code_object.extract()
                                                       ->get_defining_module());
    auto compiled = context.thread()->compile_in_module(
        L"list\n", StartRule::File, implementation.extract(),
        LanguageMode::StandardsCompliant);
    ASSERT_FALSE(compiled.has_exception());
    StackHeapRoot<CodeObject> code(context.thread(), compiled.value());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    auto original_list = [&] {
        return Value::from_oop(context.vm().list_class());
    };
    auto check_list = [&] {
        Value result = context.thread()->run_clovervm_code_object(code.get());
        EXPECT_EQ(original_list(), result);
    };
    check_list();
    check_list();
    ASSERT_TRUE(
        delete_module_global(context.thread(), implementation.extract(),
                             interned_string(context.thread(), L"list")));
    Value result = context.thread()->run_clovervm_code_object(code.get());
    EXPECT_TRUE(result.is_exception_marker());
    ASSERT_TRUE(context.thread()->has_pending_exception());
    expect_thread_python_error(context.thread(), L"NameError",
                               L"name 'list' is not defined");
    context.thread()->clear_pending_exception();
    ASSERT_TRUE(
        implementation.extract()
            ->set_own_property(context.thread(),
                               interned_string(context.thread(), L"list"),
                               original_list())
            .value());
    check_list();
}

TEST(Interpreter,
     exported_python_builtins_keep_private_dependencies_during_callbacks)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Value result = context.run_file(LR"(
import builtins
Next = next
Len = len
Stop = StopIteration
class Iterator:
    def __next__(self):
        builtins.len = None
        raise Stop
iterator = Iterator()
# Warm both paths before a callback replaces the public dependency.
assert Next(iter([4])) == 4
assert Next(iter(()), 7) == 7
try:
    assert Next(iterator, 9) == 9
    assert Next(iter(()), 8) == 8
    assert Len((1, 2)) == 2
finally:
    builtins.len = Len
True
)");
    EXPECT_EQ(Value::True(), result);
}

TEST(Interpreter, conditional_expression_precedence_and_contexts)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
assert (1 if True else 2) == 1
assert (1 if False else 2) == 2
assert (1 or 2 if False else 3) == 3
assert (1 if False else 2 if True else 3) == 2
assert ((1 if False else 2) if True else 3) == 2
assert (1 if (False if True else True) else 2) == 2
assert (1 if 0 else 2) == 2
assert (1 if None else 2) == 2
assert (1 if -3 else 2) == 1
assert (1 if 0.0 else 2) == 2
assert (1 if 1.5 else 2) == 1
def identity(value): return value
assert identity(1 if False else 2) == 2
values = [1 if True else 2, 3 if False else 4]
assert values[0] == 1
assert values[1] == 4
assert values[0 if True else 1] == 1
assert (10 + (1 if False else 2)) == 12
True
)"));
}

TEST(Interpreter, conditional_expression_is_lazy_and_preserves_identity)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
trace = 0
def condition(value):
    global trace
    trace = trace * 10 + 1
    return value
def arm(value):
    global trace
    trace = trace * 10 + 2
    return value
def fail(): raise ValueError("unselected")
left = [1]
right = [2]
assert (arm(left) if condition(True) else fail()) is left
assert trace == 12
trace = 0
assert (fail() if condition(False) else arm(right)) is right
assert trace == 12
assert (left if True else missing) is left
assert (missing if False else right) is right
True
)"));
}

TEST(Interpreter, conditional_expression_propagates_exceptions)
{
    expect_python_error(L"def fail(): raise ValueError('condition')\n"
                        L"1 if fail() else 2\n",
                        L"ValueError", L"condition");
    expect_python_error(L"def fail(): raise ValueError('arm')\n"
                        L"fail() if True else 2\n",
                        L"ValueError", L"arm");
    expect_python_error(L"def fail(): raise ValueError('arm')\n"
                        L"1 if False else fail()\n",
                        L"ValueError", L"arm");
    test::VmTestContext context;
    EXPECT_EQ(Value::from_smi(1),
              context.run_file(L"1 if 'supported' else 2\n"));
}

TEST(Interpreter, conditional_expression_analyzes_local_reads_in_both_arms)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def choose(flag):
    left = 1
    right = 2
    return left if flag else right
assert choose(True) == 1
assert choose(False) == 2
def skip_missing(flag):
    result = 1 if flag else missing
    missing = 2
    return result
assert skip_missing(True) == 1
True
)"));
    expect_python_error(L"def f(flag):\n"
                        L"    result = missing if flag else 2\n"
                        L"    missing = 1\n"
                        L"    return result\n"
                        L"f(True)\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'missing' where it is "
                        L"not associated with a value");
    expect_python_error(L"def f(flag):\n"
                        L"    result = 1 if flag else missing\n"
                        L"    missing = 2\n"
                        L"    return result\n"
                        L"f(False)\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'missing' where it is "
                        L"not associated with a value");
    expect_python_error(L"def f():\n"
                        L"    result = 1 if missing else 2\n"
                        L"    missing = True\n"
                        L"    return result\n"
                        L"f()\n",
                        L"UnboundLocalError",
                        L"cannot access local variable 'missing' where it is "
                        L"not associated with a value");
}

TEST(Interpreter, range_accepts_bool_arguments_in_calls_and_direct_loops)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def collect(iterator):
    values = []
    for value in iterator: values.append(value)
    return values
assert collect(range(False)) == []
assert collect(range(True)) == [0]
assert collect(range(False, True)) == [0]
assert collect(range(False, 3, True)) == [0, 1, 2]
values = []
for value in range(False): values.append(value)
assert values == []
for value in range(True): values.append(value)
assert values == [0]
values = []
for value in range(False, True): values.append(value)
assert values == [0]
values = []
for value in range(False, 3, True): values.append(value)
assert values == [0, 1, 2]
True
)"));
}

TEST(Interpreter, range_accepts_small_heap_integer_arguments)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
class I(int): pass
def collect(iterator):
    values = []
    for value in iterator: values.append(value)
    return values
assert collect(range(I(0))) == []
assert collect(range(I(4))) == [0, 1, 2, 3]
assert collect(range(I(-2), I(3))) == [-2, -1, 0, 1, 2]
assert collect(range(I(5), I(-2), I(-2))) == [5, 3, 1, -1]
values = []
for value in range(I(0)): values.append(value)
assert values == []
for value in range(I(4)): values.append(value)
assert values == [0, 1, 2, 3]
values = []
for value in range(I(-2), I(3)): values.append(value)
assert values == [-2, -1, 0, 1, 2]
values = []
for value in range(I(5), I(-2), I(-2)): values.append(value)
assert values == [5, 3, 1, -1]
for value in values: assert value.__class__ is int
True
)"));
}

TEST(Interpreter, range_normalized_zero_steps_raise_value_error)
{
    for(const wchar_t *step: {L"False", L"I(0)"})
    {
        std::wstring prefix = L"class I(int): pass\n";
        std::wstring args = L"1, 4, " + std::wstring(step);
        expect_python_error((prefix + L"range(" + args + L")\n").c_str(),
                            L"ValueError", L"range() arg 3 must not be zero");
        expect_python_error((prefix + L"for x in range(" + args +
                             L"):\n"
                             L"    raise AssertionError\n")
                                .c_str(),
                            L"ValueError", L"range() arg 3 must not be zero");
    }
}

TEST(Interpreter, range_conversion_errors_are_catchable_on_both_paths)
{
    for(const wchar_t *args: {L"'bad'", L"'bad', 3", L"0, 'bad'",
                              L"0, 3, 'bad'", L"I(0), 'bad', I(1)"})
    {
        std::wstring prefix = L"class I(int): pass\ndef fail():\n";
        std::wstring suffix =
            L"\ntry:\n    fail()\nexcept TypeError as e:\n"
            L"    assert str(e) == 'range() arguments must be integers'\n"
            L"else: raise AssertionError\nTrue\n";
        for(bool direct_loop: {false, true})
        {
            std::wstring body =
                direct_loop ? L"    for value in range(" + std::wstring(args) +
                                  L"):\n"
                                  L"        raise AssertionError"
                            : L"    return range(" + std::wstring(args) + L")";
            test::VmTestContext context;
            EXPECT_EQ(Value::True(),
                      context.run_file((prefix + body + suffix).c_str()));
        }
    }
}

TEST(Interpreter, range_big_integer_overflow_is_catchable_on_both_paths)
{
    for(int64_t integer: {value_smi_min - 1, value_smi_max + 1})
    {
        std::wstring huge = std::to_wstring(integer);
        for(const std::wstring &args:
            {huge, huge + L", 3", L"0, " + huge, L"0, 3, " + huge})
        {
            for(bool direct_loop: {false, true})
            {
                std::wstring body = direct_loop
                                        ? L"    for value in range(" + args +
                                              L"):\n"
                                              L"        raise AssertionError"
                                        : L"    return range(" + args + L")";
                std::wstring source =
                    L"def fail():\n" + body +
                    L"\ntry:\n    fail()\nexcept OverflowError as e:\n"
                    L"    assert str(e) == 'integer overflow'\n"
                    L"else: raise AssertionError\nTrue\n";
                test::VmTestContext context;
                EXPECT_EQ(Value::True(), context.run_file(source.c_str()));
            }
        }
    }
}

TEST(Interpreter, range_rebinding_preserves_direct_loop_fallback)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
class I(int): pass
def range(stop): return [stop]
stop = I(3)
count = 0
for value in range(stop):
    assert value is stop
    count += 1
assert count == 1
True
)"));
}

TEST(Interpreter,
     native_and_compiler_errors_use_canonical_rebound_exception_classes)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    ModuleObject *builtins = context.vm().global_builtins_module().extract();
    const wchar_t *names[] = {L"TypeError", L"AssertionError", L"NameError",
                              L"UnboundLocalError", L"ValueError"};
    ClassObject *classes[std::size(names)];
    for(size_t idx = 0; idx < std::size(names); ++idx)
    {
        classes[idx] = context.thread()->class_for_builtin_name(names[idx]);
        ASSERT_TRUE(builtins
                        ->set_own_property(
                            context.thread(),
                            interned_string(context.thread(), names[idx]),
                            Value::None())
                        .value());
    }
    // Compile after rebinding: with-statement lowering embeds a canonical
    // TypeError, and runtime assertion/global/native errors must do the same.
    CodeObject *code = context.compile_file(LR"(
import builtins
assert TypeError is None
assert builtins.AssertionError is None
assert builtins.UnboundLocalError is None
def missing_local_read():
    return value
    value = 1
def missing_local_delete():
    del value
for operation in (missing_local_read, missing_local_delete):
    try:
        operation()
    except OriginalUnboundLocalError as error:
        assert error.__class__ is OriginalUnboundLocalError
    else:
        assert False
try:
    int.__new__(float, 4)
except OriginalTypeError:
    pass
else:
    assert False
try:
    with object():
        pass
except OriginalTypeError:
    pass
else:
    assert False
try:
    assert False
except OriginalAssertionError:
    pass
try:
    missing_global
except OriginalNameError:
    pass
else:
    assert False
try:
    int("invalid integer")
except OriginalValueError:
    pass
else:
    assert False
True
)");
    for(size_t idx = 0; idx < std::size(names); ++idx)
    {
        TValue<String> alias = context.vm().get_or_create_interned_string_value(
            std::wstring(L"Original") + names[idx]);
        ASSERT_TRUE(code->get_defining_module()
                        .extract()
                        ->set_own_property(context.thread(), alias,
                                           Value::from_oop(classes[idx]))
                        .value());
    }
    EXPECT_EQ(Value::True(), context.thread()->run_clovervm_code_object(code));
}

TEST(Interpreter, if_short_circuit_tests_each_operand_once)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
class A:
    def __bool__(self):
        self.calls += 1
        return self.calls == 1

def fail():
    raise AssertionError

a = A()
a.calls = 0
if a or fail():
    pass
else:
    assert False
assert a.calls == 1

a.calls = 0
x = a or fail()
if x:
    assert False
assert x is a
assert a.calls == 2

class B:
    def __len__(self):
        self.calls += 1
        return self.calls - 1

b = B()
b.calls = 0
if False:
    assert False
elif not ((b and fail()) or False):
    pass
else:
    assert False
assert b.calls == 1

class Bad:
    def __bool__(self):
        raise ValueError

try:
    if Bad() and fail():
        assert False
except ValueError:
    pass
else:
    assert False
True
)"));
}

TEST(Interpreter, conditional_expressions_and_assertions_short_circuit)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
events = []
class A:
    def __bool__(self):
        events.append("test")
        return True

def message():
    events.append("message")
    return "failed"

a = A()
assert a or False, message()
assert events == ["test"]
x = a if a or False else message()
assert x is a
assert events == ["test", "test"]
if ((a or False) if True else message()):
    events.append("body")
if (message() if False else (a or False)):
    events.append("body")
assert events == ["test", "test", "test", "body", "test", "body"]
try:
    assert not (a or False), message()
except AssertionError:
    pass
else:
    assert False
assert events == ["test", "test", "test", "body", "test", "body", "test", "message"]
True
)"));
}

TEST(Interpreter, chained_condition_preserves_operands_and_tests_results_once)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
events = []
class Result:
    def __bool__(self):
        events.append("test")
        return self.truth

class Item:
    def __lt__(self, other):
        events.append("compare")
        return result

def item(n):
    events.append(n)
    return Item()

result = Result()
result.truth = False
if item(1) < item(2) < item(3):
    assert False
assert events == [1, 2, "compare", "test"]
events = []
if not (item(1) < item(2) < item(3)):
    pass
else:
    assert False
assert events == [1, 2, "compare", "test"]
events = []
x = item(1) < item(2) < item(3)
assert x is result
assert events == [1, 2, "compare", "test"]
events = []
result.truth = True
assert item(1) < item(2) < item(3) < item(4)
assert events == [1, 2, "compare", "test", 3, "compare", "test", 4, "compare", "test"]

class Bad:
    def __bool__(self):
        raise ValueError

result = Bad()
events = []
try:
    if item(1) < item(2) < item(3):
        assert False
except ValueError:
    pass
else:
    assert False
assert events == [1, 2, "compare"]
True
)"));
}

TEST(Interpreter, while_short_circuit_preserves_cleanup_and_else)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
events = []
class A:
    def __bool__(self):
        self.calls += 1
        return self.calls <= 2

a = A()
a.calls = 0
while a or False:
    try:
        events.append(a.calls)
        continue
    finally:
        events.append("cleanup")
else:
    events.append("else")
assert events == [1, "cleanup", 2, "cleanup", "else"]
assert a.calls == 3

class Result:
    def __bool__(self):
        self.calls += 1
        return self.calls > 2

class Item:
    def __lt__(self, other):
        return result

result = Result()
result.calls = 0
n = 0
while not (Item() < Item() < Item()):
    n += 1
    if n > 2:
        break
else:
    n += 10
assert n == 12
assert result.calls == 4

n = 0
while (n < 1 and True) or not (n > 2):
    n += 1
    if n == 2:
        break
else:
    assert False
assert n == 2
True
)"));
}

TEST(Interpreter, numeric_bool_methods_validate_receivers_and_subclass_payloads)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
for value in (0, 1, -1, True, False, 2**100, -(2**100)):
    expected = value != 0
    assert int.__bool__(value) is expected
    assert value.__bool__() is expected
class PlainInt(int):
    pass
for value in (PlainInt(0), PlainInt(1)):
    assert value.__bool__() is (value != 0)
class I(int):
    def __bool__(self):
        return False
for value in (I(0), I(1), I(-1), I(2**100)):
    assert int.__bool__(value) is (value != 0)
    assert value.__bool__() is False
class F(float):
    pass
for value in (0.0, -0.0, 1.5, -1.5, F(0.0), F(-0.0), F(1.5)):
    expected = value != 0.0
    assert float.__bool__(value) is expected
    assert value.__bool__() is expected
for pair in ((int.__bool__, 1.0), (float.__bool__, 1),
             (int.__bool__, None), (float.__bool__, None)):
    method = pair[0]
    invalid = pair[1]
    try:
        method(invalid)
    except TypeError:
        pass
    else:
        assert False
True
)"));
}

TEST(Interpreter, int_bool_resolver_registers_allocation_free_exact_handlers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Value method = context.vm().int_class()->get_own_property(
        interned_string(context.thread(), L"__bool__"));
    ASSERT_TRUE(has_native_layout<Function>(method));
    auto resolver = method.get_ptr<Function>()
                        ->code_object.extract()
                        ->trusted_handler_resolver;
    ASSERT_NE(nullptr, resolver);
    StackRoot<Value> boxed_zero(
        context.thread(),
        context.thread()
            ->make_object_value<BigInt>(UninitializedBigIntDigitsTag{}, 0,
                                        signum_t{0})
            .raw_value());
    StackRoot<Value> large(context.thread(), context.run_file(L"2**100\n"));
    ASSERT_TRUE(has_native_layout<BigInt>(large.value()));
    for(Value value: {Value::from_smi(0), Value::from_smi(-1), Value::False(),
                      Value::True(), boxed_zero.value(), large.value()})
    {
        auto resolution = resolver(&context.vm(), ShapeKey::from_value(value),
                                   ShapeKey::from_value(Value::not_present()),
                                   TrustedHandlerOperandOrder::Normal,
                                   TrustedHandlerArity::Unary);
        ASSERT_TRUE(resolution.has_trusted_handler());
        EXPECT_EQ(value == Value::from_smi(0) || value == Value::False() ||
                          value == boxed_zero.value()
                      ? Value::False()
                      : Value::True(),
                  resolution.unary(context.thread(), value));
        auto metadata = context.vm().trusted_handler_metadata(
            erase_trusted_handler_target(resolution.unary));
        ASSERT_TRUE(metadata.has_value());
        EXPECT_EQ(TrustedHandlerEffects::None, metadata->effects);
    }
    StackRoot<Value> subclass(context.thread(),
                              context.run_file(L"class I(int): pass\nI(0)\n"));
    ASSERT_TRUE(has_native_layout<BigInt>(subclass.value()));
    EXPECT_FALSE(resolver(&context.vm(), ShapeKey::from_value(subclass.value()),
                          ShapeKey::from_value(Value::not_present()),
                          TrustedHandlerOperandOrder::Normal,
                          TrustedHandlerArity::Unary)
                     .has_trusted_handler());
    EXPECT_FALSE(resolver(&context.vm(), ShapeKey::from_value(Value::True()),
                          ShapeKey::from_value(Value::not_present()),
                          TrustedHandlerOperandOrder::Normal,
                          TrustedHandlerArity::Binary)
                     .has_trusted_handler());
}

static OperatorWalkDescriptor
walk_truthiness_for_test(test::VmTestContext &context, Value receiver)
{
    return walk_operator_table<NotImplementedPolicy::ReturnValue>(
        context.thread(), OperatorDispatchTableId::Truthiness, 0,
        OperatorCacheability::CacheableDirectOnly, receiver,
        Value::not_present(), Value::not_present());
}

TEST(Interpreter, truthiness_walker_selects_methods_without_calling_python)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> values(context.thread(), context.run_file(LR"(
class Both:
    def __bool__(self): raise AssertionError
    def __len__(self): raise AssertionError
class Inherited(Both): pass
class Length:
    def __len__(self): raise AssertionError
(Both(), Inherited(), Length())
)"));
    ASSERT_TRUE(has_native_layout<Tuple>(values.value()));
    Tuple *tuple = values.value().get_ptr<Tuple>();
    for(size_t idx = 0; idx < tuple->size(); ++idx)
    {
        Value receiver = tuple->item_unchecked(idx);
        auto selected = walk_truthiness_for_test(context, receiver);
        ASSERT_EQ(OperatorWalkStatus::CallUntrustedFunction, selected.status);
        const wchar_t *name = idx == 2 ? L"__len__" : L"__bool__";
        Value expected = load_attr(
            context.thread(),
            Value::from_oop(context.thread()->class_of_value(receiver)),
            interned_string(context.thread(), name));
        ASSERT_TRUE(has_native_layout<Function>(expected));
        EXPECT_EQ(expected.get_ptr<Function>(), selected.cache_entry.function);
        EXPECT_EQ(idx == 2 ? TruthResultKind::Length : TruthResultKind::Bool,
                  selected.cache_entry.truth_result_kind);
        EXPECT_TRUE(selected.cache_entry.matches_unary(receiver));
        EXPECT_TRUE(selected.cache_entry.has_self);
        EXPECT_EQ(1u, selected.cache_entry.n_args);
        EXPECT_FALSE(context.thread()->has_pending_exception());
        OperatorInlineCache copy = selected.cache_entry;
        EXPECT_EQ(selected.cache_entry.truth_result_kind,
                  copy.truth_result_kind);
        copy.clear();
        EXPECT_TRUE(copy.empty());
        EXPECT_EQ(TruthResultKind::Bool, copy.truth_result_kind);
    }
}

TEST(Interpreter,
     truthiness_walker_replays_registered_numeric_and_default_handlers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    const wchar_t *sources[] = {L"0\n", L"2**100\n", L"0.0\n", L"1.5\n",
                                L"object()\n"};
    const Value expected[] = {Value::False(), Value::True(), Value::False(),
                              Value::True(), Value::True()};
    for(size_t idx = 0; idx < std::size(sources); ++idx)
    {
        StackRoot<Value> receiver(context.thread(),
                                  context.run_file(sources[idx]));
        auto selected = walk_truthiness_for_test(context, receiver.value());
        ASSERT_EQ(OperatorWalkStatus::CallTrustedHandler, selected.status);
        EXPECT_EQ(TruthResultKind::Bool,
                  selected.cache_entry.truth_result_kind);
        ASSERT_TRUE(selected.cache_entry.matches_unary(receiver.value()));
        EXPECT_EQ(expected[idx], selected.cache_entry.trusted_handler.unary(
                                     context.thread(), receiver.value()));
        auto metadata = context.vm().trusted_handler_metadata(
            selected.cache_entry.trusted_handler.target(
                TrustedHandlerArity::Unary));
        ASSERT_TRUE(metadata.has_value());
        EXPECT_EQ(TrustedHandlerEffects::None, metadata->effects);
    }
    StackRoot<Value> receiver(context.thread(),
                              context.run_file(L"object()\n"));
    auto uncached = walk_operator_table<NotImplementedPolicy::ReturnValue>(
        context.thread(), OperatorDispatchTableId::Truthiness, 0,
        OperatorCacheability::Uncacheable, receiver.value(),
        Value::not_present(), Value::not_present());
    EXPECT_EQ(OperatorWalkStatus::NativeResult, uncached.status);
    EXPECT_EQ(Value::True(), uncached.result);
    EXPECT_TRUE(uncached.cache_entry.empty());
}

TEST(Interpreter,
     truthiness_length_selection_tracks_current_container_not_cached_truth)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> values(context.thread(),
                            context.run_file(L"([], (), {}, '', b'')\n"));
    ASSERT_TRUE(has_native_layout<Tuple>(values.value()));
    Tuple *tuple = values.value().get_ptr<Tuple>();
    for(size_t idx = 0; idx < tuple->size(); ++idx)
    {
        auto selected =
            walk_truthiness_for_test(context, tuple->item_unchecked(idx));
        ASSERT_EQ(OperatorWalkStatus::CallUntrustedFunction, selected.status);
        EXPECT_EQ(TruthResultKind::Length,
                  selected.cache_entry.truth_result_kind);
        EXPECT_TRUE(
            selected.cache_entry.matches_unary(tuple->item_unchecked(idx)));
    }
    Value receiver = tuple->item_unchecked(0);
    auto selected = walk_truthiness_for_test(context, receiver);
    receiver.get_ptr<List>()->append(context.thread(), Value::from_smi(1));
    EXPECT_TRUE(selected.cache_entry.matches_unary(receiver));
    auto after = walk_truthiness_for_test(context, receiver);
    EXPECT_EQ(selected.cache_entry.function, after.cache_entry.function);
    EXPECT_EQ(TruthResultKind::Length, after.cache_entry.truth_result_kind);
}

TEST(Interpreter, truthiness_walker_does_not_fall_back_from_present_bad_methods)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    const wchar_t *sources[] = {
        L"class C:\n    __bool__ = None\n    def __len__(self): raise "
        L"AssertionError\nC()\n",
        L"class C:\n    def __bool__(self, extra): raise AssertionError\n    "
        L"def __len__(self): raise AssertionError\nC()\n",
        L"class C:\n    __len__ = None\nC()\n",
    };
    for(const wchar_t *source: sources)
    {
        StackRoot<Value> receiver(context.thread(), context.run_file(source));
        ASSERT_FALSE(receiver.value().is_exception_marker());
        auto selected = walk_truthiness_for_test(context, receiver.value());
        EXPECT_EQ(OperatorWalkStatus::PropagatePendingException,
                  selected.status);
        ASSERT_TRUE(context.thread()->has_pending_exception());
        EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
                  context.thread()
                      ->pending_exception_object()
                      .extract()
                      ->get_shape()
                      ->get_class());
        context.thread()->clear_pending_exception();
    }
}

static TrustedResolution truth_test_skip_resolver(VirtualMachine *, ShapeKey,
                                                  ShapeKey,
                                                  TrustedHandlerOperandOrder,
                                                  TrustedHandlerArity)
{
    return TrustedResolution::known_not_implemented_skip_method();
}

TEST(Interpreter, truthiness_walker_retains_callable_after_arithmetic_skip_hint)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> receiver(
        context.thread(),
        context.run_file(
            L"class C:\n    def __bool__(self): return NotImplemented\n    def "
            L"__len__(self): raise AssertionError\nC()\n"));
    Value method = load_attr(
        context.thread(),
        Value::from_oop(context.thread()->class_of_value(receiver.value())),
        interned_string(context.thread(), L"__bool__"));
    ASSERT_TRUE(has_native_layout<Function>(method));
    CodeObject *code = method.get_ptr<Function>()->code_object.extract();
    code->trusted_handler_resolver = truth_test_skip_resolver;
    auto selected = walk_truthiness_for_test(context, receiver.value());
    EXPECT_EQ(OperatorWalkStatus::CallUntrustedFunction, selected.status);
    EXPECT_EQ(method.get_ptr<Function>(), selected.cache_entry.function);
    EXPECT_EQ(TruthResultKind::Bool, selected.cache_entry.truth_result_kind);
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

TEST(
    Interpreter,
    truthiness_cache_guards_method_addition_replacement_deletion_and_inheritance)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackHeapRoot<CodeObject> code(context.thread(), context.compile_file(LR"(
class Base: pass
class C(Base): pass
value = C()
def length(self): raise AssertionError
def boolean(self): raise AssertionError
def other_boolean(self): raise AssertionError
)"));
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(code.get())
                     .is_exception_marker());
    StackRoot<> receiver(context.thread(),
                         load_global_from_module_for_test(
                             context.thread(), code.get(),
                             interned_string(context.thread(), L"value")));
    // Store the entry in a CodeObject so callable/cell roots follow production
    // ownership.
    code->inline_caches.operator_caches.emplace_back();
    OperatorInlineCache &cache = code->inline_caches.operator_caches.back();
    const wchar_t *mutations[] = {
        L"Base.__len__ = length\n", L"Base.__bool__ = boolean\n",
        L"Base.__bool__ = other_boolean\n", L"del Base.__bool__\n",
        L"del Base.__len__\n"};
    const TruthResultKind expected[] = {
        TruthResultKind::Length, TruthResultKind::Bool, TruthResultKind::Bool,
        TruthResultKind::Length, TruthResultKind::Bool};
    auto install = [&](const OperatorInlineCache &entry) {
        ensure_write_barrier(context.thread(), code.get());
        cache = entry;
    };
    install(walk_truthiness_for_test(context, receiver.value()).cache_entry);
    ASSERT_FALSE(cache.trusted_handler.is_null());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    for(size_t idx = 0; idx < std::size(mutations); ++idx)
    {
        ASSERT_TRUE(cache.matches_unary(receiver.value()));
        auto change = context.thread()->compile_in_module(
            mutations[idx], StartRule::File,
            code->get_defining_module().extract(),
            LanguageMode::StandardsCompliant);
        ASSERT_FALSE(change.has_exception());
        ASSERT_FALSE(context.thread()
                         ->run_clovervm_code_object(change.value())
                         .is_exception_marker());
        EXPECT_FALSE(cache.matches_unary(receiver.value()));
        auto selected = walk_truthiness_for_test(context, receiver.value());
        EXPECT_EQ(expected[idx], selected.cache_entry.truth_result_kind);
        EXPECT_EQ(idx == 4 ? OperatorWalkStatus::CallTrustedHandler
                           : OperatorWalkStatus::CallUntrustedFunction,
                  selected.status);
        install(selected.cache_entry);
        EXPECT_TRUE(cache.matches_unary(receiver.value()));
    }
}

TEST(Interpreter, to_bool_dispatches_heap_values_and_validates_lengths)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    struct Case
    {
        const wchar_t *source;
        Value expected;
    };
    const Case cases[] = {
        {L"[]", Value::False()},
        {L"[1]", Value::True()},
        {L"()", Value::False()},
        {L"(1,)", Value::True()},
        {L"{}", Value::False()},
        {L"{1: 2}", Value::True()},
        {L"''", Value::False()},
        {L"'x'", Value::True()},
        {L"b''", Value::False()},
        {L"b'x'", Value::True()},
        {L"2**100", Value::True()},
        {L"object()", Value::True()},
        {L"class I(int): pass\nI(0)", Value::False()},
        {L"class I(int): pass\nI(1)", Value::True()},
        {L"class C:\n    def __bool__(self): return False\n    def "
         L"__len__(self): raise AssertionError\nC()",
         Value::False()},
        {L"class Base:\n    def __bool__(self): return True\nclass C(Base): "
         L"pass\nC()",
         Value::True()},
        {L"class C:\n    def __len__(self): return False\nC()", Value::False()},
        {L"class C:\n    def __bool__(self, value=False): return value\nC()",
         Value::False()},
        {L"class C:\n    def __len__(*args, **kwargs): return len(args)\nC()",
         Value::True()},
        {L"class I(int):\n    def __bool__(self): raise AssertionError\nclass "
         L"C:\n    def __len__(self): return I(0)\nC()",
         Value::False()},
        {L"class I(int): pass\nclass C:\n    def __len__(self): return "
         L"I(1)\nC()",
         Value::True()},
        {L"class C:\n    def __len__(self): return 2**63-1\nC()",
         Value::True()},
    };
    for(const auto &item: cases)
    {
        StackRoot<Value> receiver(context.thread(),
                                  context.run_file(item.source));
        ASSERT_FALSE(receiver.value().is_exception_marker());
        for(Bytecode opcode: {Bytecode::ToBool, Bytecode::ToBoolNot})
        {
            CodeObject *code = make_truthiness_conversion_code(
                context, opcode, receiver.value());
            Value expected =
                opcode == Bytecode::ToBool
                    ? item.expected
                    : (item.expected == Value::True() ? Value::False()
                                                      : Value::True());
            EXPECT_EQ(expected,
                      context.thread()->run_clovervm_code_object(code));
            EXPECT_EQ(expected,
                      context.thread()->run_clovervm_code_object(code));
        }
    }
}

TEST(Interpreter, to_bool_propagates_callback_and_return_validation_errors)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    struct Case
    {
        const wchar_t *body;
        const wchar_t *type;
        const wchar_t *message;
    };
    const Case cases[] = {
        {L"def __bool__(self): return 1", L"TypeError",
         L"__bool__ should return bool"},
        {L"def __bool__(self): return NotImplemented", L"TypeError",
         L"__bool__ should return bool"},
        {L"def __bool__(self): raise RuntimeError('callback')", L"RuntimeError",
         L"callback"},
        {L"def __len__(self): return -1", L"ValueError",
         L"__len__() should return >= 0"},
        {L"def __len__(self): return -(2**100)", L"ValueError",
         L"__len__() should return >= 0"},
        {L"def __len__(self): return 2**63", L"OverflowError",
         L"integer overflow"},
        {L"def __len__(self): return 0.0", L"TypeError",
         L"__len__() should return an integer"},
        {L"def __len__(self): raise RuntimeError('length callback')",
         L"RuntimeError", L"length callback"},
    };
    for(const auto &item: cases)
    {
        std::wstring source = L"class C:\n    ";
        source += item.body;
        source += L"\nC()\n";
        StackRoot<Value> receiver(context.thread(),
                                  context.run_file(source.c_str()));
        ASSERT_FALSE(receiver.value().is_exception_marker());
        for(Bytecode opcode: {Bytecode::ToBool, Bytecode::ToBoolNot})
        {
            CodeObject *code = make_truthiness_conversion_code(
                context, opcode, receiver.value());
            for(int replay = 0; replay < 2; ++replay)
            {
                EXPECT_TRUE(context.thread()
                                ->run_clovervm_code_object(code)
                                .is_exception_marker());
                expect_thread_python_error(context.thread(), item.type,
                                           item.message);
                context.thread()->clear_pending_exception();
            }
        }
    }
}

TEST(Interpreter, to_bool_continuation_preserves_kind_across_same_site_reentry)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = context.run_file(LR"(
class Container:
    def __init__(self, value): self.value = value
    def __contains__(self, ignored): return self.value
def convert(value): return 1 in Container(value)
class Length:
    def __len__(self): return 2
class Bool:
    def __bool__(self): return True
class OuterBool:
    def __bool__(self):
        convert(Length())
        return 1
class OuterLength:
    def __len__(self):
        convert(Bool())
        return 2
caught = False
try:
    convert(OuterBool())
except TypeError:
    caught = True
(caught, convert(OuterLength()))
)");
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    EXPECT_EQ(Value::True(), result.get_ptr<Tuple>()->item_unchecked(0));
    EXPECT_EQ(Value::True(), result.get_ptr<Tuple>()->item_unchecked(1));
}

TEST(Interpreter, to_bool_tracks_mutation_and_calls_selected_method_once)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
class Container:
    def __init__(self, value): self.value = value
    def __contains__(self, ignored): return self.value
def convert(value): return 1 in Container(value)
calls = []
class C:
    def __bool__(self):
        calls.append(1)
        del C.__bool__
        return False
    def __len__(self):
        calls.append(2)
        return 3
c = C()
a = convert(c)
b = convert(c)
(a, b, len(calls), calls[0], calls[1])
)");
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *tuple = result.get_ptr<Tuple>();
    EXPECT_EQ(Value::False(), tuple->item_unchecked(0));
    EXPECT_EQ(Value::True(), tuple->item_unchecked(1));
    EXPECT_EQ(Value::from_smi(2), tuple->item_unchecked(2));
    EXPECT_EQ(Value::from_smi(1), tuple->item_unchecked(3));
    EXPECT_EQ(Value::from_smi(2), tuple->item_unchecked(4));
}

TEST(Interpreter, to_bool_disassembly_hides_embedded_finisher)
{
    test::VmTestContext context;
    CodeObject *code = make_truthiness_conversion_code(
        context, Bytecode::ToBool, Value::True());
    std::string printed = fmt::to_string(*code);
    EXPECT_NE(std::string::npos, printed.find("ToBool"));
    EXPECT_EQ(std::string::npos, printed.find("FinishTruthiness"));
    EXPECT_NE(std::string::npos, printed.find("    8 Return"));
    EXPECT_EQ(Value::True(), context.thread()->run_clovervm_code_object(code));
}

struct MethodLoadTestCode
{
    CodeObject *code;
    uint32_t load_pc;
    RegisterIndex pair_reg;
};

static MethodLoadTestCode
make_method_load_test_code(test::VmTestContext &context,
                           const wchar_t *attribute = L"method")
{
    auto name =
        context.vm().get_or_create_interned_string_value(L"<method-load>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(),
        context.thread()->make_internal_raw<Scope>(context.thread(), nullptr),
        name);
    builder.configure_positional_function(2);
    uint32_t load_pc;
    RegisterIndex pair_reg;
    {
        CodeObjectBuilder::TemporaryReg pair(builder, 2);
        pair_reg = pair[0];
        uint32_t attr =
            builder
                .allocate_constant(interned_string(context.thread(), attribute))
                .value();
        builder.emit_mov(0, pair[1], parameter_register(0)).value();

        JumpTarget handler(&builder);
        ExceptionTableRangeBuilder protected_load(&builder, handler);
        load_pc = builder.emit_load_method(0, pair[1], attr, pair[0]).value();
        protected_load.close();

        JumpTarget return_receiver(&builder);
        builder.emit_ldar(0, parameter_register(1)).value();
        builder.emit_jump_if_true(0, return_receiver).value();
        builder.emit_ldar(0, pair[0]).value();
        builder.emit_return(0).value();
        return_receiver.resolve().value();
        builder.emit_ldar(0, pair[1]).value();
        builder.emit_return(0).value();

        handler.resolve().value();
        builder.emit_drain_active_exception_into(0, pair[0]).value();
        builder.emit_ldar(0, pair[0]).value();
        builder.emit_return(0).value();
    }
    return {builder.finalize().value(), load_pc, pair_reg};
}

TEST(Interpreter, load_method_destination_alone_widens_both_entries)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<Value> base(thread, context.run_file(LR"(
class C:
    @property
    def method(self):
        return 42
C()
)"));
    ASSERT_FALSE(base.value().is_exception_marker());
    for(uint32_t index: {129u, 32769u})
    {
        CodeObjectBuilder builder(
            &context.vm(), nullptr, context.vm().global_builtins_module(),
            nullptr,
            context.vm().get_or_create_interned_string_value(L"<method>"));
        uint32_t receiver = builder.allocate_constant(base.value()).value();
        uint32_t name =
            builder.allocate_constant(interned_string(thread, L"method"))
                .value();
        uint32_t pc;
        {
            CodeObjectBuilder::TemporaryReg regs(builder, index + 2);
            builder.emit_lda_constant(0, receiver).value();
            builder.emit_star(0, regs[0]).value();
            pc =
                builder.emit_load_method(1, regs[0], name, regs[index]).value();
            builder.emit_ldar(2, regs[index]).value();
        }
        builder.emit_return(2).value();
        CodeObject *code = builder.finalize().value();
        OperandWidth width =
            index == 129 ? OperandWidth::Wide16 : OperandWidth::Wide32;
        BytecodeInstruction head = decode_instruction(*code, pc);
        ASSERT_EQ(Bytecode::LoadMethod, head.encoded_opcode());
        EXPECT_EQ(width, head.width());
        ASSERT_TRUE(head.continuation_pc_offset().has_value());
        BytecodeInstruction tail =
            decode_instruction(*code, *head.continuation_pc_offset());
        ASSERT_EQ(Bytecode::FinishLoadMethod, tail.encoded_opcode());
        EXPECT_EQ(width, tail.width());
        EXPECT_EQ(head.next_pc_offset(), tail.next_pc_offset());
        for(uint32_t i = pc; i < head.next_pc_offset(); ++i)
            EXPECT_EQ(1u, code->source_offsets[i]);
        for(int pass = 0; pass < 2; ++pass)
            EXPECT_EQ(Value::from_smi(42),
                      thread->run_clovervm_code_object(code));
    }
}

TEST(Interpreter, load_method_pair_decodes_as_one_instruction)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    MethodLoadTestCode test = make_method_load_test_code(context);
    BytecodeInstruction load = decode_instruction(*test.code, test.load_pc);
    ASSERT_EQ(Bytecode::LoadMethod, load.semantic_opcode());
    ASSERT_EQ(test.load_pc + 4, load.continuation_pc_offset());
    EXPECT_EQ(test.load_pc + 6, load.next_pc_offset());
    ASSERT_EQ(4u, load.operands().size());
    EXPECT_EQ(test.pair_reg - 1, load.operands()[0].value);
    EXPECT_EQ(test.pair_reg, load.operands()[3].value);
    int32_t pair_offset = test.pair_reg;
    ASSERT_EQ(1u, load.sources().size());
    EXPECT_EQ(pair_offset - 1, load.sources()[0].frame_offset);
    ASSERT_EQ(3u, load.destinations().size());
    EXPECT_EQ(pair_offset, load.destinations()[0].frame_offset);
    EXPECT_EQ(pair_offset - 1, load.destinations()[1].frame_offset);
    EXPECT_TRUE(load.destinations()[2].is_accumulator());

    BytecodeInstruction finish =
        decode_instruction(*test.code, test.load_pc + 4);
    EXPECT_EQ(Bytecode::FinishLoadMethod, finish.semantic_opcode());
    EXPECT_EQ(load.next_pc_offset(), finish.next_pc_offset());
    ASSERT_EQ(1u, finish.sources().size());
    EXPECT_TRUE(finish.sources()[0].is_accumulator());
    ASSERT_EQ(2u, finish.destinations().size());
    EXPECT_EQ(pair_offset, finish.destinations()[0].frame_offset);
    EXPECT_EQ(pair_offset - 1, finish.destinations()[1].frame_offset);

    std::string printed = fmt::to_string(*test.code);
    EXPECT_NE(std::string::npos, printed.find("LoadMethod"));
    EXPECT_EQ(std::string::npos, printed.find("FinishLoadMethod"));
    BytecodeDecoder decoder(*test.code);
    const BytecodeBlock &block = decoder.blocks().front();
    size_t load_count = 0;
    for(const BytecodeInstruction &instruction: block.instructions())
    {
        load_count += instruction.encoded_opcode() == Bytecode::LoadMethod;
        EXPECT_NE(Bytecode::FinishLoadMethod, instruction.encoded_opcode());
    }
    EXPECT_EQ(1u, load_count);
}

TEST(Interpreter, load_method_pair_replays_binding_and_class_slot_replacement)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    ThreadState *thread = context.thread();
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
def function(*args):
    pass

class Base:
    method = function

class Child(Base):
    pass

static_wrapper = staticmethod(function)
class Static:
    method = static_wrapper

class Candidate:
    pass

candidate = Candidate()
class MutableProtocol:
    method = candidate

def getter(self, obj, owner):
    return 42

def install_getter():
    Candidate.__get__ = getter

def read_property(obj):
    return 7

def new_property_getter(obj):
    return 8

prop = property(read_property)
class WithProperty:
    method = prop

def replace_property_getter():
    prop.__init__(new_property_getter)

instance = Child()
shadow = Child()
shadow.method = function
own_wrapper = Child()
own_wrapper.method = static_wrapper
static = Static()
wrapped = classmethod(function)
with_property = WithProperty()
)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };

    MethodLoadTestCode test = make_method_load_test_code(context);
    StackRoot<TValue<Function>> load(
        thread, thread->make_object_value<Function>(
                    TValue<CodeObject>::from_oop(test.code),
                    Optional<TValue<String>>::none()));
    auto cache =
        [](TValue<Function> loader) -> const AttributeReadInlineCache & {
        return loader.extract()
            ->code_object.extract()
            ->inline_caches.attribute_read_caches[0];
    };
    auto check_pair = [&](Value base, Value callable, Value receiver) {
        StackRoot<Value> target(thread, base);
        StackRoot<Value> expected_callable(thread, callable);
        StackRoot<Value> expected_receiver(thread, receiver);
        Value actual_callable = thread->call_clovervm_function(
            load.value(), target.value(), Value::False());
        EXPECT_EQ(expected_callable.value(), actual_callable);
        Value actual_receiver = thread->call_clovervm_function(
            load.value(), target.value(), Value::True());
        EXPECT_EQ(expected_receiver.value(), actual_receiver);
    };

    Value instance = global(L"instance");
    check_pair(instance, global(L"function"), instance);
    EXPECT_TRUE(cache(load.value()).matches(global(L"instance")));
    check_pair(global(L"shadow"), global(L"function"), Value::not_present());
    check_pair(global(L"own_wrapper"), global(L"static_wrapper"),
               Value::not_present());
    check_pair(global(L"static"), global(L"function"), Value::not_present());

    ASSERT_TRUE(cache(load.value()).matches(global(L"static")));
    EXPECT_EQ(AttributeReadPlanKind::StaticMethodGet,
              cache(load.value()).plan.kind);
    check_pair(global(L"Child"), global(L"function"), Value::not_present());

    ASSERT_TRUE(cache(load.value()).matches(global(L"Child")));
    auto base = [&] { return native_cast<ClassObject>(global(L"Base")); };
    auto set_method = [&](Value value) {
        return base()
            ->set_own_property(context.thread(),
                               interned_string(thread, L"method"), value)
            .value();
    };
    Shape *shape = base()->get_shape();
    ASSERT_TRUE(set_method(global(L"wrapped")));
    EXPECT_EQ(shape, base()->get_shape());
    EXPECT_FALSE(cache(load.value()).matches(global(L"Child")));
    for(const wchar_t *receiver: {L"Child", L"instance"})
    {
        Value result = thread->call_clovervm_function(
            load.value(), global(receiver), Value::False());
        ASSERT_TRUE(has_native_layout<BoundMethod>(result));
        BoundMethod *bound = native_cast<BoundMethod>(result);
        EXPECT_EQ(global(L"function"), bound->callable());
        EXPECT_EQ(global(L"Child"), bound->receiver());
        EXPECT_EQ(Value::not_present(),
                  thread->call_clovervm_function(load.value(), global(receiver),
                                                 Value::True()));
    }
    EXPECT_FALSE(cache(load.value()).matches(global(L"Child")));

    ASSERT_TRUE(set_method(Value::None()));
    check_pair(global(L"Child"), Value::None(), Value::not_present());
    ASSERT_TRUE(set_method(Value::NotImplemented()));
    check_pair(global(L"Child"), Value::NotImplemented(), Value::not_present());

    ASSERT_TRUE(set_method(global(L"function")));
    check_pair(global(L"Child"), global(L"function"), Value::not_present());
    EXPECT_TRUE(cache(load.value()).matches(global(L"Child")));

    auto name =
        context.vm().get_or_create_interned_string_value(L"<attribute-load>");
    CodeObjectBuilder attr_builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(),
        thread->make_internal_raw<Scope>(thread, nullptr), name);
    attr_builder.configure_positional_function(1);
    uint32_t attr_name =
        attr_builder.allocate_constant(interned_string(thread, L"method"))
            .value();
    attr_builder.emit_load_attr(0, parameter_register(0), attr_name).value();
    attr_builder.emit_return(0).value();
    CodeObject *attr_code = attr_builder.finalize().value();
    StackRoot<TValue<Function>> load_attr(
        thread, thread->make_object_value<Function>(
                    TValue<CodeObject>::from_oop(attr_code),
                    Optional<TValue<String>>::none()));

    check_pair(global(L"MutableProtocol"), global(L"candidate"),
               Value::not_present());
    EXPECT_FALSE(cache(load.value()).matches(global(L"MutableProtocol")));
    for(int i = 0; i < 2; ++i)
    {
        Value result = thread->call_clovervm_function(
            load_attr.value(), global(L"MutableProtocol"));
        EXPECT_EQ(global(L"candidate"), result);
    }
    EXPECT_FALSE(cache(load_attr.value()).matches(global(L"MutableProtocol")));
    EXPECT_EQ(Value::None(), thread->call_clovervm_function(
                                 TValue<Function>::from_value_assumed(
                                     global(L"install_getter"))));
    check_pair(global(L"MutableProtocol"), Value::from_smi(42),
               Value::not_present());
    EXPECT_EQ(Value::from_smi(42),
              thread->call_clovervm_function(load_attr.value(),
                                             global(L"MutableProtocol")));

    check_pair(global(L"with_property"), Value::from_smi(7),
               Value::not_present());
    ASSERT_TRUE(cache(load.value()).matches(global(L"with_property")));
    EXPECT_EQ(Value::None(), thread->call_clovervm_function(
                                 TValue<Function>::from_value_assumed(
                                     global(L"replace_property_getter"))));
    EXPECT_TRUE(cache(load.value()).matches(global(L"with_property")));
    check_pair(global(L"with_property"), Value::from_smi(8),
               Value::not_present());

    MethodLoadTestCode none_test =
        make_method_load_test_code(context, L"__str__");
    StackRoot<TValue<Function>> load_none(
        thread, thread->make_object_value<Function>(
                    TValue<CodeObject>::from_oop(none_test.code),
                    Optional<TValue<String>>::none()));
    EXPECT_EQ(Value::None(),
              thread->call_clovervm_function(load_none.value(), Value::None(),
                                             Value::True()));
}

struct MethodLoadReturnCheck
{
    CodeObject *caller;
    uint32_t continuation_pc;
    unsigned observations = 0;
};

static void check_method_load_return_safepoint(
    void *opaque, ThreadState *thread, Value accumulator, Value *,
    CodeObject *code, uint32_t pc_offset, const PublishedFrameState &record)
{
    auto &check = *static_cast<MethodLoadReturnCheck *>(opaque);
    if(code != check.caller || pc_offset != check.continuation_pc)
    {
        return;
    }
    ++check.observations;
    EXPECT_EQ(Bytecode::FinishLoadMethod,
              read_bytecode_header(code->code.data() + pc_offset).opcode);
    EXPECT_EQ(code->interpreted_pc_for_offset(pc_offset), record.resume_pc);
    EXPECT_EQ(accumulator, record.accumulator_or_not_present);
    ASSERT_TRUE(accumulator.is_collectible_ptr());
    visit_native_stack_root_slots(
        *thread, NativeStackWalk::from_native_safepoint(),
        [&](HeapReferenceSlot slot) {
            EXPECT_NE(accumulator.as.ptr, slot.load_pointer());
        });
    auto roots = cl::test::collect_thread_roots(*thread);
    EXPECT_TRUE(roots.contains(accumulator.as.ptr));
}

TEST(Interpreter, load_method_getter_returns_to_finisher_with_rooted_result)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    ThreadState *thread = context.thread();
    Value base = context.run_file(LR"(
class Descriptor:
    def __get__(self, obj, owner):
        return [42]

class C:
    method = Descriptor()

C()
)");
    StackRoot<Value> rooted_base(thread, base);
    MethodLoadTestCode test = make_method_load_test_code(context);
    StackRoot<TValue<Function>> load(
        thread, thread->make_object_value<Function>(
                    TValue<CodeObject>::from_oop(test.code),
                    Optional<TValue<String>>::none()));
    MethodLoadReturnCheck check{test.code, test.load_pc + 4};
    context.vm().set_safepoint_callback_for_testing(
        check_method_load_return_safepoint, &check);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = thread->call_clovervm_function(
        load.value(), rooted_base.value(), Value::False());
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(1u, check.observations);
    ASSERT_TRUE(has_native_layout<List>(result));
    TValue<List> list = TValue<List>::from_value_assumed(result);
    EXPECT_EQ(Value::from_smi(42), list.extract()->item_unchecked(0));
    EXPECT_EQ(Value::not_present(),
              thread->call_clovervm_function(load.value(), rooted_base.value(),
                                             Value::True()));
}

TEST(Interpreter, load_method_getter_reenters_and_unwinds_to_caller)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    ThreadState *thread = context.thread();
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
failure = ValueError("getter failed")

class InnerDescriptor:
    def __get__(self, obj, owner):
        return 42

class Inner:
    method = InnerDescriptor()

class OuterDescriptor:
    def __get__(self, obj, owner):
        return load(inner, False)

class Outer:
    method = OuterDescriptor()

class FailingDescriptor:
    def __get__(self, obj, owner):
        raise failure

class Failing:
    method = FailingDescriptor()

inner = Inner()
outer = Outer()
failing = Failing()
)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };

    MethodLoadTestCode test = make_method_load_test_code(context);
    StackRoot<TValue<Function>> load(
        thread, thread->make_object_value<Function>(
                    TValue<CodeObject>::from_oop(test.code),
                    Optional<TValue<String>>::none()));
    store_global_to_module_for_test(context, module.get(), L"load",
                                    load.value().raw_value());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_EQ(Value::from_smi(42),
              thread->call_clovervm_function(load.value(), global(L"outer"),
                                             Value::False()));
    Value failure = thread->call_clovervm_function(
        load.value(), global(L"failing"), Value::False());
    EXPECT_EQ(global(L"failure"), failure);
    EXPECT_FALSE(thread->has_pending_exception());
}

struct MethodCallTestCode
{
    CodeObject *code;
    uint32_t call_pc;
    RegisterIndex pair_reg;
    RegisterIndex keyword_reg;
};

static MethodCallTestCode
make_method_call_test_code(test::VmTestContext &context, Bytecode opcode,
                           uint8_t n_pos_args,
                           std::optional<const wchar_t *> attribute)
{
    ThreadState *thread = context.thread();
    auto name =
        context.vm().get_or_create_interned_string_value(L"<method-call>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(),
        thread->make_internal_raw<Scope>(thread, nullptr), name);
    builder.configure_positional_function(attribute.has_value() ? 1 : 2);

    uint32_t call_pc;
    RegisterIndex pair_reg;
    RegisterIndex keyword_reg;
    {
        CodeObjectBuilder::TemporaryReg keyword(builder);
        CodeObjectBuilder::TemporaryReg pair(builder, uint32_t(n_pos_args) + 2);
        keyword_reg = keyword[0];
        pair_reg = pair[0];
        if(attribute.has_value())
        {
            uint32_t attr =
                builder.allocate_constant(interned_string(thread, *attribute))
                    .value();
            builder.emit_load_method(0, parameter_register(0), attr, pair[0])
                .value();
        }
        else
        {
            builder.emit_mov(0, pair[0], parameter_register(0)).value();
            builder.emit_mov(0, pair[1], parameter_register(1)).value();
        }
        for(uint32_t i = 0; i < n_pos_args; ++i)
        {
            builder.emit_lda_smi(0, int8_t(7 + i)).value();
            builder.emit_star(0, pair[2 + i]).value();
        }
        if(opcode == Bytecode::CallMethodKeyword)
        {
            StackRoot<TValue<Tuple>> names(thread,
                                           thread->make_object_value<Tuple>(1));
            names.extract()->initialize_item_unchecked(
                thread, 0, interned_string(thread, L"flag").raw_value());
            uint32_t names_idx =
                builder.allocate_constant(names.value().raw_value()).value();
            builder.emit_lda_smi(0, 13).value();
            builder.emit_star(0, keyword[0]).value();
            call_pc = builder
                          .emit_call_method_keyword(0, pair[0], n_pos_args,
                                                    keyword[0], 1, names_idx)
                          .value();
        }
        else
        {
            call_pc =
                builder.emit_call_method_positional(0, pair[0], n_pos_args)
                    .value();
        }
        builder.emit_return(0).value();
    }
    return {builder.finalize().value(), call_pc, pair_reg, keyword_reg};
}

TEST(Interpreter, call_method_reuses_call_cache_with_dynamic_receiver)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
def target(first, second=99, *, flag=0):
    return (first, second, flag)

class Receiver:
    method = target

bound = Receiver()
plain = Receiver()
plain.method = target

class Callable:
    def __call__(self, value, *, flag=0):
        return (self, value, flag)

class Holder:
    pass

callable_value = Callable()
holder = Holder()
holder.method = callable_value

class ClassMethod:
    method = classmethod(target)
)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };

    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    for(Bytecode opcode:
        {Bytecode::CallMethodPositional, Bytecode::CallMethodKeyword})
    {
        bool keyword = opcode == Bytecode::CallMethodKeyword;
        MethodCallTestCode test =
            make_method_call_test_code(context, opcode, 1, L"method");
        StackRoot<TValue<Function>> call(
            thread, thread->make_object_value<Function>(
                        TValue<CodeObject>::from_oop(test.code),
                        Optional<TValue<String>>::none()));
        BytecodeInstruction instruction =
            decode_instruction(*test.code, test.call_pc);
        ASSERT_EQ(opcode, instruction.semantic_opcode());
        EXPECT_EQ(test.call_pc + (keyword ? 7 : 4),
                  instruction.next_pc_offset());
        ASSERT_EQ(keyword ? 4u : 3u, instruction.sources().size());
        int32_t pair_offset = test.pair_reg;
        for(int32_t i = 0; i < 3; ++i)
        {
            EXPECT_EQ(pair_offset - i, instruction.sources()[i].frame_offset);
        }
        if(keyword)
        {
            EXPECT_EQ(test.keyword_reg, instruction.sources()[3].frame_offset);
        }
        ASSERT_EQ(1u, instruction.destinations().size());
        EXPECT_TRUE(instruction.destinations()[0].is_accumulator());
        EXPECT_NE(
            std::string::npos,
            fmt::to_string(*test.code)
                .find(keyword ? "CallMethodKeyword" : "CallMethodPositional"));

        auto check_call = [&](Value base, Value first, int32_t second,
                              uint32_t cache_count) {
            StackRoot<> expected(thread, first);
            Value result = thread->call_clovervm_function(call.value(), base);
            ASSERT_TRUE(has_native_layout<Tuple>(result));
            auto *tuple = native_cast<Tuple>(result);
            ASSERT_EQ(3u, tuple->size());
            EXPECT_EQ(expected.value(), tuple->item_unchecked(0));
            EXPECT_EQ(Value::from_smi(second), tuple->item_unchecked(1));
            EXPECT_EQ(Value::from_smi(keyword ? 13 : 0),
                      tuple->item_unchecked(2));
            uint32_t cached_count =
                keyword
                    ? test.code->inline_caches.keyword_call_caches[0].n_pos_args
                    : test.code->inline_caches.function_call_caches[0].n_args;
            EXPECT_EQ(cache_count, cached_count);
        };
        StackRoot<> bound(thread, global(L"bound"));
        StackRoot<> plain(thread, global(L"plain"));
        StackRoot<> holder(thread, global(L"holder"));
        check_call(bound.value(), bound.value(), 7, 2);
        check_call(bound.value(), bound.value(), 7, 2);
        check_call(plain.value(), Value::from_smi(7), 99, 1);
        check_call(plain.value(), Value::from_smi(7), 99, 1);
        check_call(bound.value(), bound.value(), 7, 2);
        check_call(holder.value(), global(L"callable_value"), 7, 1);
        check_call(holder.value(), global(L"callable_value"), 7, 1);
        Value cls = global(L"ClassMethod");
        check_call(cls, cls, 7, 1);
    }
}

TEST(Interpreter, call_method_zero_explicit_positional_arguments)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
def bound_positional(receiver):
    return receiver

def plain_positional():
    return 11

def bound_keyword(receiver, *, flag):
    return (receiver, flag)

def plain_keyword(*, flag):
    return flag
)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };

    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    for(Bytecode opcode:
        {Bytecode::CallMethodPositional, Bytecode::CallMethodKeyword})
    {
        bool keyword = opcode == Bytecode::CallMethodKeyword;
        MethodCallTestCode test =
            make_method_call_test_code(context, opcode, 0, std::nullopt);
        StackRoot<TValue<Function>> call(
            thread, thread->make_object_value<Function>(
                        TValue<CodeObject>::from_oop(test.code),
                        Optional<TValue<String>>::none()));
        StackRoot<> bound(
            thread, global(keyword ? L"bound_keyword" : L"bound_positional"));
        for(int i = 0; i < 2; ++i)
        {
            Value result = thread->call_clovervm_function(
                call.value(), bound.value(), Value::None());
            if(keyword)
            {
                ASSERT_TRUE(has_native_layout<Tuple>(result));
                auto *tuple = native_cast<Tuple>(result);
                ASSERT_EQ(2u, tuple->size());
                EXPECT_EQ(Value::None(), tuple->item_unchecked(0));
                EXPECT_EQ(Value::from_smi(13), tuple->item_unchecked(1));
            }
            else
            {
                EXPECT_EQ(Value::None(), result);
            }
        }
        Value plain = global(keyword ? L"plain_keyword" : L"plain_positional");
        EXPECT_EQ(Value::from_smi(keyword ? 13 : 11),
                  thread->call_clovervm_function(call.value(), plain,
                                                 Value::not_present()));
    }
}

TEST(Interpreter, call_method_keyword_replays_defaults_and_varargs_with_kwargs)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
class Receiver:
    def defaulted(self, first, second, missing=99, *, flag):
        return (self, first, second, flag, missing)

    def collected(self, *args, **kwargs):
        return (self, args[0], args[1], kwargs["flag"], len(args) + len(kwargs))

first = Receiver()
second = Receiver()
)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    StackRoot<> first(
        thread, load_global_from_module_for_test(
                    thread, module.get(), interned_string(thread, L"first")));
    StackRoot<> second(
        thread, load_global_from_module_for_test(
                    thread, module.get(), interned_string(thread, L"second")));
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    struct TestCase
    {
        const wchar_t *attribute;
        FunctionCallAdaptation adaptation;
        int32_t last_value;
    };
    const TestCase cases[] = {
        {L"defaulted", FunctionCallAdaptation::Defaultable, 99},
        {L"collected", FunctionCallAdaptation::Full, 3},
    };
    for(const TestCase &test_case: cases)
    {
        MethodCallTestCode test = make_method_call_test_code(
            context, Bytecode::CallMethodKeyword, 2, test_case.attribute);
        StackRoot<TValue<Function>> call(
            thread, thread->make_object_value<Function>(
                        TValue<CodeObject>::from_oop(test.code),
                        Optional<TValue<String>>::none()));
        const KeywordCallInlineCache &cache =
            test.code->inline_caches.keyword_call_caches[0];
        for(Borrowed<Value> receiver:
            {first.borrow(), second.borrow(), first.borrow()})
        {
            Value result =
                thread->call_clovervm_function(call.value(), receiver.value());
            ASSERT_TRUE(has_native_layout<Tuple>(result));
            auto *tuple = native_cast<Tuple>(result);
            ASSERT_EQ(5u, tuple->size());
            EXPECT_EQ(receiver.value(), tuple->item_unchecked(0));
            EXPECT_EQ(Value::from_smi(7), tuple->item_unchecked(1));
            EXPECT_EQ(Value::from_smi(8), tuple->item_unchecked(2));
            EXPECT_EQ(Value::from_smi(13), tuple->item_unchecked(3));
            EXPECT_EQ(Value::from_smi(test_case.last_value),
                      tuple->item_unchecked(4));
            ASSERT_EQ(keyword_adaptation_entry(test_case.adaptation),
                      cache.adaptation_entry);
            EXPECT_EQ(test_case.adaptation,
                      adaptation_kind(cache.adaptation_entry));
            EXPECT_EQ(CallTargetGuardKind::ExactCallable, cache.guard.kind);
            EXPECT_EQ(ReceiverBinding::None, cache.receiver_binding);
            EXPECT_EQ(3u, cache.n_pos_args);
        }
    }
}

struct ReturnContinuationSafepointCheck
{
    BytecodeCompoundRole role;
    test::ReclamationMode mode;
    size_t observations = 0;
};

static void check_return_continuation_roots(void *opaque, ThreadState *thread,
                                            Value accumulator, Value *fp,
                                            CodeObject *code,
                                            uint32_t pc_offset,
                                            const PublishedFrameState &record)
{
    auto &check = *static_cast<ReturnContinuationSafepointCheck *>(opaque);
    EXPECT_EQ(fp, record.frame_pointer);
    EXPECT_EQ(code->interpreted_pc_for_offset(pc_offset), record.resume_pc);
    if(pc_offset >= code->code.size() ||
       bytecode_info(Bytecode(code->code[pc_offset])).compound_role !=
           check.role)
        return;

    if((check.role == BytecodeCompoundRole::BinaryOperatorContinuation ||
        check.role == BytecodeCompoundRole::TernaryOperatorContinuation) &&
       !accumulator.is_not_implemented_singleton())
        return;

    EXPECT_EQ(accumulator, record.accumulator_or_not_present);
    EXPECT_EQ(Value::from_oop(code), record.active_code_object_or_not_present);

    Value *prefix = fp + FrameHeaderContinuationOffset;
    EXPECT_EQ(record.frame_low(), code->interpreter_frame_low(fp));
    EXPECT_TRUE(prefix[0].is_smi());
    Value saved_operand = prefix[-1];
    ASSERT_TRUE(saved_operand.is_collectible_ptr());
    HeapObject *object = saved_operand.as.ptr;
    auto roots = cl::test::collect_thread_roots(*thread);
    EXPECT_TRUE(roots.contains(object));
    bool saw_saved_operand = false;
    visit_native_stack_root_slots(
        *thread, NativeStackWalk::from_native_safepoint(),
        [&](HeapReferenceSlot slot) {
            saw_saved_operand |= slot.load_pointer() == object;
        });
    EXPECT_TRUE(saw_saved_operand);
    ++check.observations;
    if(check.mode == test::ReclamationMode::Regular)
        thread->get_machine()->request_collection(CollectionKind::Full);
}

TEST(Interpreter, generic_operator_candidate_reports_the_failing_phase)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
binding_error = AttributeError("binding")
call_error = AttributeError("call")

def fail():
    raise call_error

class BadBinding:
    def __get__(self, obj, owner):
        raise binding_error

class BadCall:
    def __get__(self, obj, owner):
        return fail

class PlainCallable:
    def __call__(self):
        return NotImplemented

class Operand:
    __neg__ = BadBinding()
    __pos__ = BadCall()
    __invert__ = PlainCallable()

operand = Operand()
original = object()
replacement = object()

def caller():
    pass

def moved_caller():
    pass
inputs = (original, replacement)

)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());

    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };
    StackRoot<TValue<Tuple>> inputs(
        thread, TValue<Tuple>::from_value_assumed(global(L"inputs")));
    StackRoot<> operand(thread, global(L"operand"));
    StackRoot<> unused1(thread, Value::not_present());
    StackRoot<> unused2(thread, Value::not_present());
    // Model a moved caller with the same frame layout and a distinct PC base.
    struct Rewrite
    {
        CodeObject *from;
        CodeObject *to;
        Borrowed<TValue<Tuple>> inputs;
    } rewrite{
        global(L"caller").get_ptr<Function>()->code_object.extract(),
        global(L"moved_caller").get_ptr<Function>()->code_object.extract(),
        inputs.borrow()};
    const uint32_t offset = bytecode_length(Bytecode::Enter);
    ASSERT_NE(rewrite.from->interpreted_pc_for_offset(offset),
              rewrite.to->interpreted_pc_for_offset(offset));
    std::vector<Value> frame(rewrite.from->interpreter_above_fp_slots +
                                 rewrite.from->get_interpreter_below_fp_slots(),
                             Value::not_present());
    Value *fp =
        rewrite.from->interpreter_frame_pointer(frame.data() + frame.size());
    fp[FrameHeaderCodeObjectOffset] = Value::from_oop(rewrite.from);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);

    struct Case
    {
        const wchar_t *hook;
        const wchar_t *exception;
        OperatorCallOutcome outcome;
    };
    const Case cases[] = {
        {L"__neg__", L"binding_error", OperatorCallOutcome::BindingFailed},
        {L"__pos__", L"call_error", OperatorCallOutcome::CallFailed},
        {L"__invert__", nullptr, OperatorCallOutcome::Returned},
    };
    for(const Case &test_case: cases)
    {
        auto selected = resolve_special_method_read_descriptor(
            thread, operand.value(), interned_string(thread, test_case.hook));
        ASSERT_TRUE(selected.is_found());
        CodeObject *code = rewrite.from;
        const uint8_t *pc = code->interpreted_pc_for_offset(offset);
        Value accumulator = inputs.extract()->item_unchecked(0);
        context.vm().set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *,
               uint32_t, const PublishedFrameState &) {
                auto &state = *static_cast<Rewrite *>(opaque);
                Tuple *cells = state.inputs.extract();
                thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                    HeapObject *object = slot.load_pointer();
                    if(object == state.from)
                        slot.rewrite_pointer(state.to);
                    else if(object == cells->item_unchecked(0).as.ptr)
                        slot.rewrite_pointer(cells->item_unchecked(1).as.ptr);
                });
            },
            &rewrite);
        auto result = invoke_operator_candidate_slow(
            *thread, {fp, pc, code, accumulator}, selected, operand, unused1,
            unused2, OperatorOperandOrder::Normal, 0);
        context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
        EXPECT_EQ(test_case.outcome, result.outcome);
        EXPECT_EQ(rewrite.to, code);
        EXPECT_EQ(rewrite.to->interpreted_pc_for_offset(offset), pc);
        EXPECT_EQ(inputs.extract()->item_unchecked(1), accumulator);
        if(test_case.exception != nullptr)
        {
            EXPECT_TRUE(result.value.is_exception_marker());
            ASSERT_TRUE(thread->has_pending_exception());
            EXPECT_EQ(global(test_case.exception),
                      thread->pending_exception_object().raw_value());
            thread->clear_pending_exception();
        }
        else
        {
            EXPECT_EQ(Value::NotImplemented(), result.value);
            EXPECT_FALSE(thread->has_pending_exception());
        }
    }
}

TEST(Interpreter, immediate_operator_retry_preserves_operand_and_inplace_table)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
class Left:
    def __iadd__(self, other):
        assert other == 7
        self.retried = True
        return NotImplemented

    def __add__(self, other):
        assert self.retried
        assert other == 7
        return 42

def run(value):
    value += 7
    return value

for repeat in range(3):
    assert run(Left()) == 42
True
)"));
}

TEST(Interpreter, generic_operator_reloads_arguments_after_binding)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> module(thread, context.compile_file(LR"(
class Hook:
    def __init__(self, fn):
        self.fn = fn
    def bind_arguments(self, obj, owner):
        return self.fn
    __get__ = bind_arguments

def reflected(left):
    return left is new_key

def store(key, value):
    assert key is new_key
    assert value is new_value

class Target:
    __radd__ = Hook(reflected)
    __setitem__ = Hook(store)

class Item:
    pass

key = Item()
value = Item()
new_key = Item()
new_value = Item()
target = Target()

def run():
    assert key + target
    target[key] = value
    return True
inputs = (key, value, new_key, new_value)

)"));
    ASSERT_NE(nullptr, module.get());
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };
    StackRoot<TValue<Tuple>> inputs(
        thread, TValue<Tuple>::from_value_assumed(global(L"inputs")));
    struct Observation
    {
        TValue<String> callback;
        Borrowed<TValue<Tuple>> inputs;
        int bindings = 0;
    } observed{interned_string(thread, L"bind_arguments"), inputs.borrow()};
    auto run = TValue<Function>::from_value_assumed(global(L"run"));
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *code,
           uint32_t offset, const PublishedFrameState &) {
            auto &state = *static_cast<Observation *>(opaque);
            if(code->name.value() != state.callback ||
               offset != bytecode_length(Bytecode::Enter))
                return;

            ++state.bindings;
            Tuple *cells = state.inputs.extract();
            // Rewrite only native slots so the hook must reload its arguments
            // from the roots even when the frame still holds the old values.
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                HeapObject *object = slot.load_pointer();
                if(object == cells->item_unchecked(0).as.ptr)
                    slot.rewrite_pointer(cells->item_unchecked(2).as.ptr);
                else if(object == cells->item_unchecked(1).as.ptr)
                    slot.rewrite_pointer(cells->item_unchecked(3).as.ptr);
            });
        },
        &observed);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = thread->call_clovervm_function(run);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(2, observed.bindings);
    EXPECT_EQ(Value::True(), result);
}

TEST(Interpreter, inplace_operator_retry_reloads_operands_after_reentry)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> module{context.thread(), context.compile_file(LR"(
def decline(other):
    return NotImplemented

class Fallback:
    def bind_retry(self, obj, owner):
        return decline
    __get__ = bind_retry

class Left:
    __add__ = Fallback()
    def __iadd__(self, other):
        return NotImplemented

class Right:
    def __radd__(self, other):
        return 10 * other.marker + self.marker

x = Left()
x.marker = 2
y = Right()
y.marker = 3
replacement_x = Left()
replacement_x.marker = 7
replacement_y = Right()
replacement_y.marker = 9

def retry(x, y):
    x += y
    return x
inputs = (x, y, replacement_x, replacement_y)

)")};
    ASSERT_FALSE(
        thread->run_clovervm_code_object(module.get()).is_exception_marker());
    auto global = [&](const wchar_t *name) {
        return load_global_from_module_for_test(thread, module.get(),
                                                interned_string(thread, name));
    };
    StackRoot<TValue<Tuple>> inputs(
        thread, TValue<Tuple>::from_value_assumed(global(L"inputs")));
    auto retry = TValue<Function>::from_value_assumed(global(L"retry"));
    struct Observation
    {
        CodeObject *retry;
        TValue<String> callback;
        Borrowed<TValue<Tuple>> inputs;
        Value *saved_y = nullptr;
        bool rewrote = false;
    } observed{retry.extract()->code_object.extract(),
               interned_string(thread, L"bind_retry"), inputs.borrow()};
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value accumulator, Value *,
           CodeObject *code, uint32_t offset,
           const PublishedFrameState &record) {
            auto &state = *static_cast<Observation *>(opaque);
            Tuple *cells = state.inputs.extract();
            if(code == state.retry &&
               accumulator.is_not_implemented_singleton() &&
               Bytecode(code->code[offset]) ==
                   Bytecode::CheckOperatorNotImplemented)
            {
                state.saved_y = record.frame_low();
                EXPECT_EQ(cells->item_unchecked(1), *state.saved_y);
            }
            if(code->name.value() != state.callback ||
               offset != bytecode_length(Bytecode::Enter))
            {
                return;
            }
            ASSERT_NE(nullptr, state.saved_y);
            auto rewrite = [&](HeapReferenceSlot slot) {
                if(slot.load_pointer() == cells->item_unchecked(0).as.ptr)
                {
                    slot.rewrite_pointer(cells->item_unchecked(2).as.ptr);
                }
                else if(slot.load_pointer() == cells->item_unchecked(1).as.ptr)
                {
                    slot.rewrite_pointer(cells->item_unchecked(3).as.ptr);
                }
            };
            visit_native_stack_root_slots(
                *thread, NativeStackWalk::from_native_safepoint(), rewrite);
            thread->visit_native_root_slots(rewrite);
            EXPECT_EQ(cells->item_unchecked(3), *state.saved_y);
            state.rewrote = true;
        },
        &observed);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result =
        thread->call_clovervm_function(retry, global(L"x"), global(L"y"));
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_TRUE(observed.rewrote);
    EXPECT_EQ(Value::from_smi(79), result);
}

static void check_return_safepoints_root_pending_continuation_values(
    test::ReclamationMode mode)
{
    struct Case
    {
        const char *name;
        BytecodeCompoundRole role;
        const wchar_t *source;
    };
    const Case cases[] = {
        {"native comparison", BytecodeCompoundRole::BinaryOperatorContinuation,
         LR"(
def compare(): return 2**60 + 1 > 1.0 * 2**60
for repeat in range(3): assert compare()
True
)"},
        {"Python reflected comparison",
         BytecodeCompoundRole::BinaryOperatorContinuation, LR"(
class L:
    def __lt__(self, other): return NotImplemented
class R:
    def __gt__(self, other): return True
def compare(): return L() < R()
for repeat in range(3): assert compare()
True
)"},
        {"ternary reflected pow",
         BytecodeCompoundRole::TernaryOperatorContinuation, LR"(
class M: pass
class L:
    def __pow__(self, other, mod): return NotImplemented
class ReflectedPower:
    def __get__(self, obj, owner):
        assert obj.__class__ is owner is R
        return reflected_power
def reflected_power(other, mod):
    assert other.__class__ is L
    assert mod.__class__ is M
    return 7
class R:
    __rpow__ = ReflectedPower()
def calculate(): return pow(L(), R(), M())
for repeat in range(3): assert calculate() == 7
True
)"},
        {"conditional true",
         BytecodeCompoundRole::ConditionalTruthinessContinuation, LR"(
class C:
    def __bool__(self): return True
def choose(): return C() or 7
for repeat in range(3): assert choose().__class__ is C
True
)"},
        {"conditional false",
         BytecodeCompoundRole::ConditionalTruthinessContinuation, LR"(
class C:
    def __bool__(self): return False
def choose(): return C() and 7
for repeat in range(3): assert choose().__class__ is C
True
)"},
        {"conditional length",
         BytecodeCompoundRole::ConditionalTruthinessContinuation, LR"(
class C:
    def __len__(self): return 0
def choose(): return C() and 7
for repeat in range(3): assert choose().__class__ is C
True
)"},
    };
    for(const Case &test_case: cases)
    {
        SCOPED_TRACE(test_case.name);
        test::VmTestContext context;
        ThreadState::ActivationScope activation(context.thread());
        ReturnContinuationSafepointCheck check{test_case.role, mode};
        context.vm().set_safepoint_callback_for_testing(
            check_return_continuation_roots, &check);
        context.vm().start_forcing_safepoints(
            mode == test::ReclamationMode::Regular
                ? SafepointAction::TestPoll
                : SafepointAction::ExplicitFullCollection);
        const auto before = context.vm().collection_statistics().full.count;
        // No roots or Python globals retain the temporary operands.
        EXPECT_EQ(Value::True(), context.run_file(test_case.source));
        EXPECT_GE(check.observations, 3u);
        if(mode == test::ReclamationMode::Regular)
        {
            EXPECT_GE(context.vm().collection_statistics().full.count - before,
                      check.observations);
        }
        context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    }
}

TEST(Interpreter, return_safepoints_root_pending_continuation_values)
{
    check_return_safepoints_root_pending_continuation_values(
        test::ReclamationMode::Regular);
}

TEST(HeavyInterpreter, return_safepoints_root_pending_continuation_values)
{
    check_return_safepoints_root_pending_continuation_values(
        test::ReclamationMode::EverySafepoint);
}

static void check_managed_call_entry_safepoint_scans_initialized_frame(
    test::ReclamationMode mode)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *module_code = context.compile_file(LR"(
def target(x):
    assert x
    result = x
    return result

def no_slots():
    return True

class Receiver:
    method = target

    def combine(self, first, second, third):
        return self, first, second, third

receiver = Receiver()

def pair(a, b):
    return a, b

def run():
    held = [17]
    assert target([1]) == [1]
    assert target(x=[2]) == [2]
    assert target(*([3],), **{}) == [3]
    assert receiver.method() is receiver
    assert pair([4], target([5])) == ([4], [5])
    assert pair(b=[6], a=target([7])) == ([7], [6])
    assert receiver.combine([8], third=[9], second=target([10])) == (receiver, [8], [10], [9])
    assert no_slots()
    assert held == [17]

for repeat in range(2):
    run()
True
)");
    struct Observation
    {
        test::ReclamationMode mode;
        size_t calls = 0;
        size_t no_slot_calls = 0;
    } observation{mode};
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value accumulator, Value *fp,
           CodeObject *code, uint32_t pc_offset,
           const PublishedFrameState &record) {
            ModuleObject *module = code->get_defining_module().extract();
            auto is_current_function = [&](Value function) {
                return has_native_layout<Function>(function) &&
                       function.get_ptr<Function>()->code_object.extract() ==
                           code;
            };

            auto &observation = *static_cast<Observation *>(opaque);
            if(is_current_function(module->get_own_property(
                   interned_string(thread, L"no_slots"))))
            {
                EXPECT_EQ(bytecode_length(Bytecode::Enter), pc_offset);
                EXPECT_EQ(FrameBelowFpSlots,
                          code->get_interpreter_below_fp_slots());
                ++observation.no_slot_calls;
                if(observation.mode == test::ReclamationMode::Regular)
                    thread->get_machine()->request_collection(
                        CollectionKind::Full);
                return;
            }

            Value target =
                module->get_own_property(interned_string(thread, L"target"));
            if(!is_current_function(target) ||
               pc_offset != bytecode_length(Bytecode::Enter))
            {
                return;
            }
            ++observation.calls;
            if(observation.mode == test::ReclamationMode::Regular)
                thread->get_machine()->request_collection(CollectionKind::Full);
            EXPECT_EQ(fp, record.frame_pointer);
            EXPECT_EQ(code->interpreted_pc_for_offset(pc_offset),
                      record.resume_pc);
            EXPECT_EQ(target, accumulator);
            EXPECT_EQ(target, record.accumulator_or_not_present);

            uint32_t n_slots = code->get_interpreter_below_fp_slots();

            EXPECT_EQ(code->get_padded_n_ordinary_below_frame_slots() +
                          FrameBelowFpSlots,
                      n_slots);
            EXPECT_EQ(fp - n_slots, record.frame_low());
            for(Value *slot = fp - n_slots;
                slot < fp + FrameHeaderCodeObjectOffset; ++slot)
            {
                EXPECT_EQ(Value::not_present(), *slot);
            }

            Value *caller_fp = decode_frame_payload_ptr<Value *>(
                fp[FrameHeaderPreviousFpOffset]);
            CodeObject *caller =
                caller_fp[FrameHeaderCodeObjectOffset].get_ptr<CodeObject>();
            EXPECT_EQ(caller_fp - caller->get_interpreter_below_fp_slots(),
                      fp + FrameAboveFpSlots + code->get_padded_n_parameters());
            RegisterIndex held_reg =
                caller->get_local_scope_ptr()->lookup_slot_index_local(
                    interned_string(thread, L"held"));
            ASSERT_GE(held_reg, 0);
            Value held = caller_fp[caller->register_for_scope_slot(held_reg)];
            Value argument = fp[parameter_register(0)];
            ASSERT_TRUE(held.is_collectible_ptr());
            ASSERT_TRUE(argument.is_collectible_ptr());

            auto roots = cl::test::collect_thread_roots(*thread);
            EXPECT_TRUE(roots.contains(held.as.ptr));
            EXPECT_TRUE(roots.contains(argument.as.ptr));
            EXPECT_TRUE(roots.contains(target.as.ptr));

            bool saw_held = false;
            bool saw_argument = false;
            visit_native_stack_root_slots(
                *thread, NativeStackWalk::from_native_safepoint(),
                [&](HeapReferenceSlot slot) {
                    HeapObject *object = slot.load_pointer();
                    saw_held |= object == held.as.ptr;
                    saw_argument |= object == argument.as.ptr;
                });
            EXPECT_TRUE(saw_held);
            EXPECT_TRUE(saw_argument);
        },
        &observation);
    context.vm().start_forcing_safepoints(
        mode == test::ReclamationMode::Regular
            ? SafepointAction::TestPoll
            : SafepointAction::ExplicitFullCollection);
    const auto before = context.vm().collection_statistics().full.count;
    EXPECT_EQ(Value::True(),
              context.thread()->run_clovervm_code_object(module_code));
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(14u, observation.calls);
    EXPECT_EQ(2u, observation.no_slot_calls);
    if(mode == test::ReclamationMode::Regular)
    {
        EXPECT_GE(context.vm().collection_statistics().full.count - before,
                  observation.calls + observation.no_slot_calls);
    }
}

TEST(Interpreter, managed_call_entry_safepoint_scans_initialized_frame)
{
    check_managed_call_entry_safepoint_scans_initialized_frame(
        test::ReclamationMode::Regular);
}

TEST(HeavyInterpreter, managed_call_entry_safepoint_scans_initialized_frame)
{
    check_managed_call_entry_safepoint_scans_initialized_frame(
        test::ReclamationMode::EverySafepoint);
}

TEST(Interpreter, managed_frame_shape_is_stable_at_call_branch_join)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *module_code = context.compile_file(LR"(
def optional_call():
    return 42

def probe():
    return True

def run(take_call):
    held = [17]
    if take_call:
        assert optional_call() == 42
    assert probe()
    return held == [17]

for take_call in (True, False):
    assert run(take_call)
True
)");
    struct Observation
    {
        Value *caller_fp = nullptr;
        const uint8_t *return_pc = nullptr;
        size_t probes = 0;
        size_t optional_calls = 0;
    } observation;
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *fp,
           CodeObject *code, uint32_t pc_offset,
           const PublishedFrameState &record) {
            if(pc_offset != bytecode_length(Bytecode::Enter))
            {
                return;
            }
            auto &observation = *static_cast<Observation *>(opaque);
            ModuleObject *module = code->get_defining_module().extract();
            auto is_function = [&](const wchar_t *name) {
                Value function =
                    module->get_own_property(interned_string(thread, name));
                return has_native_layout<Function>(function) &&
                       function.get_ptr<Function>()->code_object.extract() ==
                           code;
            };
            if(is_function(L"optional_call"))
            {
                ++observation.optional_calls;
            }
            if(!is_function(L"probe"))
            {
                return;
            }

            Value *caller_fp = decode_frame_payload_ptr<Value *>(
                fp[FrameHeaderPreviousFpOffset]);
            auto *caller =
                caller_fp[FrameHeaderCodeObjectOffset].get_ptr<CodeObject>();
            const uint8_t *return_pc =
                decode_frame_payload_ptr<const uint8_t *>(
                    caller_fp[FrameHeaderSavedPcOffset]);
            if(observation.probes == 0)
            {
                observation.caller_fp = caller_fp;
                observation.return_pc = return_pc;
            }
            EXPECT_EQ(observation.caller_fp, caller_fp);
            EXPECT_EQ(observation.return_pc, return_pc);
            EXPECT_EQ(observation.probes++ == 0 ? Value::True()
                                                : Value::False(),
                      caller_fp[parameter_register(0)]);
            EXPECT_EQ(caller_fp - caller->get_interpreter_below_fp_slots(),
                      fp + FrameAboveFpSlots + code->get_padded_n_parameters());
            EXPECT_EQ(record.frame_low(),
                      fp - code->get_interpreter_below_fp_slots());

            RegisterIndex held_reg =
                caller->get_local_scope_ptr()->lookup_slot_index_local(
                    interned_string(thread, L"held"));
            ASSERT_GE(held_reg, 0);
            Value held = caller_fp[caller->register_for_scope_slot(held_reg)];
            ASSERT_TRUE(held.is_collectible_ptr());
            auto roots = cl::test::collect_thread_roots(*thread);
            EXPECT_TRUE(roots.contains(held.as.ptr));
        },
        &observation);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_EQ(Value::True(),
              context.thread()->run_clovervm_code_object(module_code));
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(2u, observation.probes);
    EXPECT_EQ(1u, observation.optional_calls);
}

struct TruthinessSafepointCheck
{
    CodeObject *callback;
    CodeObject *caller;
    Borrowed<Value> receiver;
    bool saves_receiver;
    size_t observations = 0;
    size_t loop_polls = 0;
};

static void check_truthiness_callback_roots(void *opaque, ThreadState *thread,
                                            Value, Value *fp, CodeObject *code,
                                            uint32_t pc_offset,
                                            const PublishedFrameState &record)
{
    auto &check = *static_cast<TruthinessSafepointCheck *>(opaque);
    EXPECT_EQ(fp, record.frame_pointer);
    EXPECT_EQ(code->interpreted_pc_for_offset(pc_offset), record.resume_pc);
    if(code == check.caller)
    {
        Bytecode opcode =
            read_bytecode_header(code->code.data() + pc_offset).opcode;
        if(opcode == Bytecode::LoopJumpIfTrue ||
           opcode == Bytecode::LoopJumpIfFalse)
        {
            EXPECT_EQ(check.receiver.value(),
                      record.accumulator_or_not_present);
            ++check.loop_polls;
        }
    }
    if(code != check.callback)
        return;
    Value *caller_fp =
        decode_frame_payload_ptr<Value *>(fp[FrameHeaderPreviousFpOffset]);

    Value *prefix = caller_fp + FrameHeaderContinuationOffset;
    EXPECT_EQ(check.caller->interpreter_frame_low(caller_fp),
              fp + FrameAboveFpSlots + code->get_padded_n_parameters());
    EXPECT_LE(record.frame_low(), prefix - 2);
    EXPECT_EQ(Value::from_smi(int64_t(TruthResultKind::Bool)), prefix[0]);
    EXPECT_EQ(check.saves_receiver ? check.receiver.value()
                                   : Value::not_present(),
              prefix[-1]);
    EXPECT_EQ(check.receiver.value(), fp[parameter_register(0)]);
    auto roots = cl::test::collect_thread_roots(*thread);
    EXPECT_TRUE(roots.contains(check.receiver.value().as.ptr));
    ++check.observations;
}

TEST(Interpreter,
     to_bool_keeps_continuation_state_visible_at_callback_safepoints)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> receiver(
        context.thread(),
        context.run_file(
            L"def ping(): pass\nclass C:\n    def __bool__(self):\n"
            L"        ping()\n        return False\nC()\n"));
    Value method = load_attr(
        context.thread(),
        Value::from_oop(context.thread()->class_of_value(receiver.value())),
        interned_string(context.thread(), L"__bool__"));
    ASSERT_TRUE(has_native_layout<Function>(method));
    CodeObject *caller = make_truthiness_conversion_code(
        context, Bytecode::ToBool, receiver.value());
    TruthinessSafepointCheck check{
        method.get_ptr<Function>()->code_object.extract(), caller,
        receiver.borrow(), false};
    context.vm().set_safepoint_callback_for_testing(
        check_truthiness_callback_roots, &check);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_EQ(Value::False(),
              context.thread()->run_clovervm_code_object(caller));
    EXPECT_GT(check.observations, 0u);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
}

TEST(Interpreter,
     to_bool_not_continuation_preserves_kind_across_same_site_reentry)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = context.run_file(LR"(
class Container:
    def __init__(self, value): self.value = value
    def __contains__(self, ignored): return self.value
def convert(value): return 1 not in Container(value)
class Length:
    def __len__(self): return 2
class Bool:
    def __bool__(self): return True
class OuterBool:
    def __bool__(self):
        convert(Length())
        return 1
class OuterLength:
    def __len__(self):
        convert(Bool())
        return 2
caught = False
try:
    convert(OuterBool())
except TypeError:
    caught = True
(caught, convert(OuterLength()))
)");
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    EXPECT_EQ(Value::True(), result.get_ptr<Tuple>()->item_unchecked(0));
    EXPECT_EQ(Value::False(), result.get_ptr<Tuple>()->item_unchecked(1));
}

TEST(Interpreter, python_not_and_not_in_call_once_and_follow_class_mutation)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
calls = []
class C:
    def __bool__(self):
        calls.append(1)
        del C.__bool__
        return False
    def __len__(self):
        calls.append(2)
        return 3
class Container:
    def __contains__(self, value): return value
def negate(value): return not value
c = C()
a = negate(c)
b = negate(c)
d = c not in Container()
(a, b, d, len(calls), calls[0], calls[1], calls[2], not NotImplemented)
)");
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *tuple = result.get_ptr<Tuple>();
    const Value expected[] = {Value::True(),      Value::False(),
                              Value::False(),     Value::from_smi(3),
                              Value::from_smi(1), Value::from_smi(2),
                              Value::from_smi(2), Value::False()};
    for(size_t idx = 0; idx < std::size(expected); ++idx)
        EXPECT_EQ(expected[idx], tuple->item_unchecked(idx));
}

TEST(Interpreter, negative_truthiness_disassembly_hides_embedded_finisher)
{
    test::VmTestContext context;
    CodeObject *code = make_truthiness_conversion_code(
        context, Bytecode::ToBoolNot, Value::True());
    std::string printed = fmt::to_string(*code);
    EXPECT_NE(std::string::npos, printed.find("ToBoolNot"));
    EXPECT_EQ(std::string::npos, printed.find("FinishTruthiness"));
    EXPECT_NE(std::string::npos, printed.find("    8 Return"));
    EXPECT_EQ(Value::False(), context.thread()->run_clovervm_code_object(code));
}

TEST(Interpreter, conditional_truthiness_preserves_values_and_calls_once)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
log = []
class Bool:
    def __init__(self, answer): self.answer = answer
    def __bool__(self):
        log.append(1)
        return self.answer
    def __len__(self): raise AssertionError
class Length:
    def __init__(self, answer): self.answer = answer
    def __len__(self):
        log.append(2)
        return self.answer
class I(int):
    def __bool__(self): raise AssertionError
class BoxedLength:
    def __len__(self): return I(0)
other = object()
def choose_or(value): return value or other
def choose_and(value): return value and other
for value in (Bool(True), Length(2), object(), [1], (1,), {'x': 1}, 'x', b'x', 2**100, 1.0):
    assert choose_or(value) is value
    assert choose_or(value) is value
    assert choose_and(value) is other
for value in (Bool(False), Length(0), BoxedLength(), [], (), {}, '', b'', 0.0):
    assert choose_or(value) is other
    assert choose_and(value) is value
    assert choose_and(value) is value
log.clear()
t = Bool(True)
f = Bool(False)
assert (t if t else f) is t
assert (t if f else f) is f
assert len(log) == 2
assert NotImplemented or other is NotImplemented
assert (NotImplemented and other) is other
class Countdown:
    def __init__(self): self.remaining = 3
    def __bool__(self):
        self.remaining -= 1
        return self.remaining >= 0
counter = Countdown()
n = 0
while counter: n += 1
assert n == 3
assert counter.remaining == -1
True
)");
    EXPECT_EQ(Value::True(), result);
}

TEST(Interpreter, conditional_truthiness_reentry_and_mutation_use_saved_state)
{
    test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = context.run_file(LR"(
other = object()
def choose_or(value): return value or other
def choose_and(value): return value and other
class InnerLength:
    def __len__(self): return 0
class InnerBool:
    def __bool__(self): return False
class OuterBool:
    def __bool__(self):
        choose_or(InnerLength())
        choose_and(InnerLength())
        return 1
class OuterLength:
    def __len__(self):
        choose_or(InnerBool())
        choose_and(InnerBool())
        return 2
for fn in (choose_or, choose_and):
    try: fn(OuterBool())
    except TypeError: pass
    else: raise AssertionError
outer = OuterLength()
assert choose_or(outer) is outer
assert choose_and(outer) is other
log = []
class Mutates:
    def __bool__(self):
        log.append(1)
        del Mutates.__bool__
        return False
    def __len__(self):
        log.append(2)
        return 2
m = Mutates()
assert choose_or(m) is other
assert choose_or(m) is m
assert choose_and(m) is other
assert log == [1, 2, 2]
True
)");
    EXPECT_EQ(Value::True(), result);
}

TEST(Interpreter, conditional_truthiness_validates_before_branching)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
def test_true(value): return value or 1
def test_false(value): return value and 1
class BadBool:
    def __bool__(self): return NotImplemented
    def __len__(self): raise AssertionError
class BadLength:
    def __len__(self): return 0.0
class NegativeLength:
    def __len__(self): return -(2**100)
class OverflowLength:
    def __len__(self): return 2**63
class Raises:
    def __bool__(self): raise RuntimeError('callback')
class MaximumLength:
    def __len__(self): return 2**63-1
for fn in (test_true, test_false):
    for value in (BadBool(), BadLength()):
        try: fn(value)
        except TypeError: pass
        else: raise AssertionError
    try: fn(NegativeLength())
    except ValueError: pass
    else: raise AssertionError
    try: fn(OverflowLength())
    except OverflowError: pass
    else: raise AssertionError
    try: fn(Raises())
    except RuntimeError as e: assert str(e) == 'callback'
    else: raise AssertionError
maximum = MaximumLength()
assert test_true(maximum) is maximum
assert test_false(maximum) == 1
True
)");
    EXPECT_EQ(Value::True(), result);
}

static CodeObject *
make_conditional_truthiness_code(test::VmTestContext &context, Bytecode opcode,
                                 Value value)
{
    TValue<String> name = context.vm().get_or_create_interned_string_value(
        L"<conditional-truthiness-test>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    uint32_t constant = builder.allocate_constant(value).value();
    builder.emit_lda_constant(0, constant).value();
    JumpTarget taken(&builder);
    if(opcode == Bytecode::JumpIfTrue)
        builder.emit_jump_if_true(0, taken).value();
    else if(opcode == Bytecode::JumpIfFalse)
        builder.emit_jump_if_false(0, taken).value();
    else if(opcode == Bytecode::LoopJumpIfTrue)
        builder.emit_loop_jump_if_true(0, taken).value();
    else
    {
        assert(opcode == Bytecode::LoopJumpIfFalse);
        builder.emit_loop_jump_if_false(0, taken).value();
    }
    builder.emit_return(0).value();
    taken.resolve().value();
    builder.emit_return(0).value();
    return builder.finalize().value();
}

TEST(HeavyInterpreter, LoopSafepointsPreserveTruthCallsAndIterationState)
{
    test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_EQ(Value::from_smi(42), context.run_file(LR"(
class Condition:
    calls = 0
    def __bool__(self):
        self.calls += 1
        return self.calls < 3
c = Condition()
total = 0
while c:
    total += 1
assert c.calls == 3 and total == 2
for x in range(4):
    try:
        if x == 2:
            continue
        total += x
    finally:
        total += 1
for x in [12, 20, 99]:
    if x == 99:
        break
    total += x
else:
    total = -1
total
)"));
}

TEST(Interpreter, conditional_truthiness_roots_saved_operand_and_hides_finisher)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(bool answer: {false, true})
    {
        StackRoot<Value> receiver(
            context.thread(),
            context.run_file(
                answer ? L"def ping(): pass\nclass C:\n    def "
                         L"__bool__(self):\n   "
                         L"     ping()\n        return True\nC()\n"
                       : L"def ping(): pass\nclass C:\n    def "
                         L"__bool__(self):\n   "
                         L"     ping()\n        return False\nC()\n"));
        Value method = load_attr(
            context.thread(),
            Value::from_oop(context.thread()->class_of_value(receiver.value())),
            interned_string(context.thread(), L"__bool__"));
        ASSERT_TRUE(has_native_layout<Function>(method));
        CodeObject *callback =
            method.get_ptr<Function>()->code_object.extract();
        // All four opcodes can target a forward label. The emitter chooses
        // polling sites independently of the displacement.
        for(Bytecode opcode:
            {Bytecode::JumpIfTrue, Bytecode::JumpIfFalse,
             Bytecode::LoopJumpIfTrue, Bytecode::LoopJumpIfFalse})
        {
            CodeObject *caller = make_conditional_truthiness_code(
                context, opcode, receiver.value());
            TruthinessSafepointCheck check{callback, caller, receiver.borrow(),
                                           true};
            context.vm().set_safepoint_callback_for_testing(
                check_truthiness_callback_roots, &check);
            context.vm().start_forcing_safepoints(
                cl::SafepointAction::ExplicitFullCollection);
            for(int attempt = 0; attempt < 2; ++attempt)
            {
                Value result =
                    context.thread()->run_clovervm_code_object(caller);
                EXPECT_EQ(receiver.value(), result);
            }
            const bool loop = opcode == Bytecode::LoopJumpIfTrue ||
                              opcode == Bytecode::LoopJumpIfFalse;
            EXPECT_EQ(loop ? 2u : 0u, check.loop_polls);
            EXPECT_GT(check.observations, 0u);
            context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
            std::string printed = fmt::to_string(*caller);
            EXPECT_NE(std::string::npos, printed.find(bytecode_name(opcode)));
            EXPECT_EQ(std::string::npos, printed.find("FinishJump"));
            EXPECT_NE(std::string::npos, printed.find("operator_ic[0]"));
        }
    }
}

TEST(Interpreter, sequence_ordering_caches_trusted_handlers)
{
    for(const wchar_t *expression: {L"a < b", L"a <= b", L"a > b", L"a >= b"})
    {
        for(const wchar_t *arguments: {L"[1], [2]", L"(1,), (2,)"})
        {
            SCOPED_TRACE(expression);
            SCOPED_TRACE(arguments);
            test::VmTestContext context;
            ThreadState::ActivationScope activation(context.thread());
            std::wstring source = L"def compare(a, b):\n    return ";
            source += expression;
            source += L"\ncompare(";
            source += arguments;
            source += L")\ncompare(";
            source += arguments;
            source += L")\n";
            CodeObject *code = context.compile_file(source.c_str());
            ASSERT_FALSE(context.thread()
                             ->run_clovervm_code_object(code)
                             .is_exception_marker());
            Value function = load_global_from_module_for_test(
                context.thread(), code,
                interned_string(context.thread(), L"compare"));
            const auto &caches = function.get_ptr<Function>()
                                     ->code_object.extract()
                                     ->inline_caches.operator_caches;
            ASSERT_EQ(1u, caches.size());
            const auto &cache = caches[0];
            ASSERT_FALSE(cache.trusted_handler.is_null());
            EXPECT_EQ(nullptr, cache.function);
            EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[0]);
            EXPECT_NE(nullptr, cache.operand_lookup_validity_cells[1]);
            auto metadata = context.vm().trusted_handler_metadata(
                cache.trusted_handler.target(TrustedHandlerArity::Binary));
            ASSERT_TRUE(metadata.has_value());
            EXPECT_TRUE(has_trusted_handler_effects(
                metadata->effects, TrustedHandlerEffects::CallPython |
                                       TrustedHandlerEffects::Raise |
                                       TrustedHandlerEffects::Allocate |
                                       TrustedHandlerEffects::Safepoint));
        }
    }
}

TEST(Interpreter, sequence_ordering_resolvers_preserve_operand_order)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(ClassObject *cls:
        {context.vm().list_class(), context.vm().tuple_class()})
    {
        bool is_list = cls == context.vm().list_class();
        StackRoot<Value> left(context.thread(),
                              context.run_file(is_list ? L"[1]\n" : L"(1,)\n"));
        StackRoot<Value> right(
            context.thread(), context.run_file(is_list ? L"[2]\n" : L"(2,)\n"));
        for(const wchar_t *name: {L"__lt__", L"__le__", L"__gt__", L"__ge__"})
        {
            SCOPED_TRACE(name);
            auto resolver =
                cls->get_own_property(interned_string(context.thread(), name))
                    .get_ptr<Function>()
                    ->code_object.extract()
                    ->trusted_handler_resolver;
            ASSERT_NE(nullptr, resolver);
            bool less = std::wstring(name) == L"__lt__" ||
                        std::wstring(name) == L"__le__";
            for(auto order: {TrustedHandlerOperandOrder::Normal,
                             TrustedHandlerOperandOrder::Reflected})
            {
                auto resolution =
                    resolver(&context.vm(), ShapeKey::from_value(left.value()),
                             ShapeKey::from_value(right.value()), order,
                             TrustedHandlerArity::Binary);
                ASSERT_TRUE(resolution.has_trusted_handler());
                bool expected =
                    order == TrustedHandlerOperandOrder::Normal ? less : !less;
                EXPECT_EQ(expected ? Value::True() : Value::False(),
                          resolution.binary(context.thread(), left.value(),
                                            right.value()));
            }
            EXPECT_FALSE(resolver(&context.vm(),
                                  ShapeKey::from_value(left.value()),
                                  ShapeKey::from_value(Value::from_smi(0)),
                                  TrustedHandlerOperandOrder::Normal,
                                  TrustedHandlerArity::Binary)
                             .has_trusted_handler());
            EXPECT_FALSE(resolver(&context.vm(),
                                  ShapeKey::from_value(left.value()),
                                  ShapeKey::from_value(right.value()),
                                  TrustedHandlerOperandOrder::Normal,
                                  TrustedHandlerArity::Unary)
                             .has_trusted_handler());
        }
    }
}

TEST(HeavyInterpreter,
     sequence_ordering_retains_elements_across_callback_reclamation)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(LR"(
left = []
right = []
class Element:
    def __init__(self, marker):
        self.marker = marker
    def __eq__(self, other):
        left.clear()
        right.clear()
        garbage = []
        for i in range(30):
            garbage.append(Element(i))
        assert self.marker == 7
        assert other.marker == 8
        assert [1] < [2]
        return False
left = [Element(7)]
right = [Element(8)]
assert (left < right) is False
class OrderedElement:
    def __init__(self, marker):
        self.marker = marker
    def __eq__(self, other):
        return False
    def __lt__(self, other):
        left.clear()
        right.clear()
        garbage = []
        for i in range(30):
            garbage.append(Element(i))
        assert self.marker == 7
        assert other.marker == 8
        assert (1,) < (2,)
        return self
left = [OrderedElement(7)]
right = [OrderedElement(8)]
assert (left < right).marker == 7
)");
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(HeavyInterpreter,
     bool_construction_roots_temporaries_across_reclamation_and_reentry)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    // Original regression, with the Python assertions checked on
    // CPython 3.14.5.
    CodeObject *code = context.compile_file(LR"(
class Length:
    def __init__(self, marker):
        self.marker = marker
    def __len__(self):
        garbage = []
        for i in range(30):
            garbage.append([i])
        assert self.marker == 7
        return 0
class Truth:
    def __init__(self, marker):
        self.marker = marker
    def __bool__(self):
        # Replace the shared bool.__new__ truth cache's result kind while the
        # outer invocation's Bool continuation is suspended.
        assert bool(Length(7)) is False
        garbage = []
        for i in range(30):
            garbage.append([i])
        assert self.marker == 8
        return True
for repeat in range(4):
    assert bool(Truth(8)) is True
    assert bool.__new__(bool, Truth(8)) is True
    assert bool(Length(7)) is False
class PlainTruth:
    def __bool__(self):
        return False
class ReentrantLength:
    def __len__(self):
        assert bool(PlainTruth()) is False
        # The outer integer is valid as a length, but not as a __bool__ result.
        return 2
assert bool(ReentrantLength()) is True
class Raising:
    def __bool__(self):
        assert bool(Truth(8)) is True
        raise ValueError("callback failed")
try:
    bool(Raising())
except ValueError as error:
    assert str(error) == "callback failed"
else:
    assert False
assert bool(Truth(8)) is True
)");
    ASSERT_NE(nullptr, code);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
}

TEST(Interpreter, class_body_dunder_class_shadowing_is_explicitly_unsupported)
{
    const wchar_t *bases[] = {L"", L"(object)", L"(int)"};
    const wchar_t *values[] = {L"object", L"Other", L"42"};
    for(const wchar_t *base: bases)
    {
        for(const wchar_t *value: values)
        {
            std::wstring source = L"class Other:\n    pass\nclass X";
            source += base;
            source += L":\n    __class__ = ";
            source += value;
            source += L"\n";
            expect_python_error(
                source.c_str(), L"TypeError",
                L"__class__ shadowing in class bodies is not supported");
        }
    }
}

TEST(Interpreter,
     class_body_dunder_class_rejection_is_catchable_and_preserves_binding)
{
    test::FileRunner runner(LR"(
X = 17
for i in range(3):
    try:
        class X(int):
            __class__ = object
        assert False
    except TypeError as error:
        assert str(error) == "__class__ shadowing in class bodies is not supported"
    assert X == 17
class Valid:
    pass
obj = Valid()
assert obj.__class__ is Valid
assert Valid.__class__ is type
try:
    obj.__class__ = 42
    assert False
except TypeError as error:
    assert str(error) == "__class__ assignment requires a class object"
assert obj.__class__ is Valid
)");
    EXPECT_FALSE(runner.return_value.is_exception_marker());
}

static void check_loop_entry_clears_preserve_bindings_and_control_flow(
    std::optional<SafepointAction> action)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    if(action)
        context.vm().start_forcing_safepoints(*action);
    Value result = context.run_file(LR"(
def last(items):
    for value in items:
        pass
    return value
def condition_value(n):
    while (value := n):
        payload = [n]
        n -= 1
    return value
def flow(n, stop):
    seen = 0
    while n:
        n -= 1
        if n == 1:
            continue
        value = [n]
        seen += value[0]
        if stop:
            break
    else:
        finished = 1
    return seen
def else_value(flag):
    while flag:
        break
    else:
        value = [7]
    return value
def for_else_value(item, items):
    for item in items:
        break
    else:
        value = [8]
    return value
def deleted(n):
    while n:
        value = [n]
        del value
        n -= 1
    return value
def preserve_parameter(value, items):
    for value in items:
        pass
    return value
def nested(rows):
    total = 0
    for row in rows:
        for item in row:
            payload = [item]
            total += payload[0]
    return total
assert last([1]) == 1
assert last([1, 2, 3]) == 3
assert condition_value(0) == 0
assert condition_value(3) == 0
assert flow(0, False) == 0
assert flow(3, False) == 2
assert flow(3, True) == 2
assert else_value(False) == [7]
assert for_else_value(0, []) == [8]
assert preserve_parameter([4], []) == [4]
assert preserve_parameter([4], [[5], [6]]) == [6]
assert nested([]) == 0
assert nested([[], [1, 2], [3]]) == 6
for case in [(last, []), (else_value, True), (deleted, 0), (deleted, 2)]:
    try:
        case[0](case[1])
    except UnboundLocalError:
        pass
    else:
        raise AssertionError("loop local must remain semantically unbound")
try:
    for_else_value(0, [1])
except UnboundLocalError:
    pass
else:
    raise AssertionError("break must skip the loop else binding")
True
)");
    EXPECT_EQ(Value::True(), result);
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

TEST(Interpreter, loop_entry_clears_preserve_bindings_and_control_flow)
{
    check_loop_entry_clears_preserve_bindings_and_control_flow(std::nullopt);
}

TEST(HeavyInterpreter, loop_entry_clears_preserve_bindings_and_control_flow)
{
    check_loop_entry_clears_preserve_bindings_and_control_flow(
        SafepointAction::ExplicitFullCollection);
}

TEST(Interpreter, unreachable_accesses_do_not_destroy_arguments)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"(
def unread(x):
    return x
    x
def undeleted(x):
    return x
    del x
def unbranched(x):
    return x
    if x:
        y = 1
def conditional_delete(x, flag):
    if flag:
        del x
    return x
def repeated_delete(x):
    del x
    del x
assert unread(7) == 7
assert undeleted(8) == 8
assert unbranched(9) == 9
assert conditional_delete(10, False) == 10
try:
    conditional_delete(10, True)
except UnboundLocalError:
    pass
else:
    raise AssertionError("deleted argument must be unbound")
try:
    repeated_delete(11)
except UnboundLocalError:
    pass
else:
    raise AssertionError("deleting an unbound argument must fail")
True
)");
    EXPECT_EQ(Value::True(), result);
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

TEST(Interpreter, selective_gc_entry_clears_preserve_bindings_and_walrus_values)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = context.run_file(LR"(
def optional(flag):
    if flag:
        x = 7
    return x
def both(flag):
    if flag:
        x = 7
    else:
        x = 9
    return x
def preserve_parameter(x, flag):
    if flag:
        x = 12
    return x
def preserve_old_operand(x, flag):
    return x + ((x := 9) if flag else 3)
def deleted(flag):
    if flag:
        x = 7
        del x
    return None
assert optional(True) == 7
try:
    optional(False)
except UnboundLocalError:
    pass
else:
    raise AssertionError("cleared storage must still be unbound")
assert both(True) == 7
assert both(False) == 9
assert preserve_parameter(4, False) == 4
assert preserve_parameter(4, True) == 12
assert preserve_old_operand(10, True) == 19
assert preserve_old_operand(10, False) == 13
assert deleted(True) is None
assert deleted(False) is None
True
)");
    EXPECT_EQ(Value::True(), result);
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

static void check_functools_reduce_retains_state_across_reclamation_and_reentry(
    test::ReclamationMode mode)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    const auto source = test::reclamation_source(mode, LR"(
from functools import reduce
class Source:
    def __init__(self): self.position = 0
    def __iter__(self): return self
    def __next__(self):
        if self.position == 12: raise StopIteration
        value = [self.position]
        self.position += 1
        if focused_collection: gc.collect()
        return value
def add(a, b):
    if focused_collection: gc.collect()
    return a + b
def accumulate(acc, item):
    garbage = [[1, 2, 3], [4, 5, 6]]
    acc.append(reduce(add, [item, [99]], []))
    return acc
result = reduce(accumulate, Source(), [])
assert len(result) == 12
assert result[0] == [0, 99]
assert result[11] == [11, 99]
error = StopIteration('callback')
def fail(a, b):
    if focused_collection: gc.collect()
    raise error
try:
    reduce(fail, Source())
    assert False
except StopIteration as caught:
    assert caught is error
)");
    CodeObject *code = context.compile_file(source.c_str());
    if(mode == test::ReclamationMode::EverySafepoint)
        context.vm().start_forcing_safepoints(
            SafepointAction::ExplicitFullCollection);
    const auto before = context.vm().collection_statistics().full.count;
    ASSERT_FALSE(
        context.thread()->run_clovervm_code_object(code).is_exception_marker());
    if(mode == test::ReclamationMode::Regular)
    {
        EXPECT_GE(context.vm().collection_statistics().full.count - before, 3u);
    }
}

TEST(Interpreter, functools_reduce_retains_state_across_reclamation_and_reentry)
{
    check_functools_reduce_retains_state_across_reclamation_and_reentry(
        test::ReclamationMode::Regular);
}

TEST(HeavyInterpreter,
     functools_reduce_retains_state_across_reclamation_and_reentry)
{
    check_functools_reduce_retains_state_across_reclamation_and_reentry(
        test::ReclamationMode::EverySafepoint);
}

static CodeObjectBuilder make_cell_test_builder(test::VmTestContext &context,
                                                uint32_t parameters = 1)
{
    auto name =
        context.vm().get_or_create_interned_string_value(L"<cell-test>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(),
        context.thread()->make_internal_raw<Scope>(context.thread(), nullptr),
        name);
    builder.configure_positional_function(parameters);
    return builder;
}

static CodeObject *make_wide_truthiness_caller(test::VmTestContext &context,
                                               Bytecode prefix, Bytecode opcode,
                                               int32_t cache)
{
    auto builder = make_cell_test_builder(context);
    {
        CodeObjectBuilder::TemporaryReg error(builder, 1);
    }
    // Let the builder reserve the scanned continuation slots, then replace
    // the compact conversion with the wide bundle under test.
    uint32_t start = builder.emit_to_bool(0).value();
    CodeObject *code = builder.finalize().value();
    code->code.resize(start);
    code->inline_caches.operator_caches.resize(cache + 1);
    bool loop = opcode == Bytecode::LoopJumpIfTrue ||
                opcode == Bytecode::LoopJumpIfFalse;
    if(loop)
    {
        // Skip a return that the loop branch can target backwards.
        code->code.insert(code->code.end(), {uint8_t(Bytecode::Jump), 1, 0,
                                             uint8_t(Bytecode::Return)});
    }
    append_wide(code, prefix, Bytecode::Ldar, {parameter_register(0)});
    uint32_t head = uint32_t(code->code.size());
    if(opcode == Bytecode::ToBool || opcode == Bytecode::ToBoolNot)
        append_wide(code, prefix, opcode, {cache});
    else
    {
        // A taken branch returns the original receiver, fallthrough returns
        // None.
        int32_t delta = 1;
        if(loop)
        {
            OperandWidth width = prefix == Bytecode::Wide16
                                     ? OperandWidth::Wide16
                                     : OperandWidth::Wide32;
            uint32_t end =
                head + bytecode_info(opcode).format_info(width).length();
            delta =
                int32_t(start + bytecode_length(Bytecode::Jump)) - int32_t(end);
        }
        append_wide(code, prefix, opcode, {cache, delta});
        code->code.push_back(uint8_t(Bytecode::LdaNone));
    }
    code->code.push_back(uint8_t(Bytecode::Return));
    // Only the head prefix is protected. A bad callback result must be
    // attributed here even when validation runs in the continuation.
    code->exception_table.push_back(
        {head, head + 1, uint32_t(code->code.size())});
    append_wide(code, prefix, Bytecode::DrainActiveExceptionInto,
                {local_register(0)});
    append_wide(code, prefix, Bytecode::Ldar, {local_register(0)});
    code->code.push_back(uint8_t(Bytecode::Return));
    code->source_offsets.resize(code->code.size());
    return code;
}

TEST(Interpreter, wide_truthiness_conversions_and_conditional_branches)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<Value> truthy(
        thread, context.run_file(
                    L"class C:\n    def __bool__(self): return True\nC()\n"));
    StackRoot<Value> falsy(
        thread,
        context.run_file(L"class C:\n    def __len__(self): return 0\nC()\n"));
    StackRoot<Value> bad_bool(
        thread,
        context.run_file(L"class C:\n    def __bool__(self): return 1\nC()\n"));
    StackRoot<Value> bad_len(
        thread,
        context.run_file(L"class C:\n    def __len__(self): return -1\nC()\n"));
    StackRoot<Value> zero_float(thread, context.run_file(L"0.0\n"));
    for(Bytecode prefix: {Bytecode::Wide16, Bytecode::Wide32})
        for(Bytecode opcode:
            {Bytecode::ToBool, Bytecode::ToBoolNot, Bytecode::JumpIfTrue,
             Bytecode::JumpIfFalse, Bytecode::LoopJumpIfTrue,
             Bytecode::LoopJumpIfFalse})
        {
            SCOPED_TRACE(bytecode_name(prefix));
            SCOPED_TRACE(bytecode_name(opcode));
            int32_t index = prefix == Bytecode::Wide16 ? 256 : 65536;
            CodeObject *caller =
                make_wide_truthiness_caller(context, prefix, opcode, index);
            StackRoot<TValue<Function>> fun(
                thread, thread->make_object_value<Function>(
                            TValue<CodeObject>::from_oop(caller),
                            Optional<TValue<String>>::none()));
            auto call = [&](Value arg) {
                return thread->call_clovervm_function(fun.value(), arg);
            };
            auto check = [&](Value value, bool truth) {
                Value expected = Value::None();
                if(opcode == Bytecode::ToBool || opcode == Bytecode::ToBoolNot)
                    expected = truth == (opcode == Bytecode::ToBool)
                                   ? Value::True()
                                   : Value::False();
                else
                {
                    bool jump_true = opcode == Bytecode::JumpIfTrue ||
                                     opcode == Bytecode::LoopJumpIfTrue;
                    expected = truth == jump_true ? value : Value::None();
                }
                EXPECT_EQ(expected, call(value));
            };
            check(Value::from_smi(0), false);
            check(Value::from_smi(7), true);
            auto &caches = caller->inline_caches.operator_caches;
            for(int i = 0; i < 2; ++i)
                check(zero_float.value(), false);
            EXPECT_FALSE(caches[index].trusted_handler.is_null());
            TruthinessSafepointCheck polls{nullptr, caller, truthy.borrow(),
                                           true};
            context.vm().set_safepoint_callback_for_testing(
                check_truthiness_callback_roots, &polls);
            context.vm().start_forcing_safepoints(SafepointAction::TestPoll);
            for(int i = 0; i < 2; ++i)
                check(truthy.value(), true);
            context.vm().stop_forcing_safepoints();
            context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
            bool loop = opcode == Bytecode::LoopJumpIfTrue ||
                        opcode == Bytecode::LoopJumpIfFalse;
            EXPECT_EQ(loop ? 2u : 0u, polls.loop_polls);
            EXPECT_TRUE(caches[index].matches_unary(truthy.value()));
            for(int i = 0; i < 2; ++i)
                check(falsy.value(), false);
            EXPECT_TRUE(caches[index].matches_unary(falsy.value()));
            EXPECT_EQ(nullptr, caches[0].operand_lookup_validity_cells[0]);
            Value error = call(bad_bool.value());
            ASSERT_TRUE(has_native_layout<ExceptionObject>(error));
            EXPECT_EQ(thread->class_for_builtin_name(L"TypeError"),
                      thread->class_of_value(error));
            error = call(bad_len.value());
            ASSERT_TRUE(has_native_layout<ExceptionObject>(error));
            EXPECT_EQ(thread->class_for_builtin_name(L"ValueError"),
                      thread->class_of_value(error));
        }
}

TEST(Interpreter, range_prep_errors_dispatch_from_the_instruction_start)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    for(OperandWidth width:
        {OperandWidth::Default, OperandWidth::Wide16, OperandWidth::Wide32})
    {
        SCOPED_TRACE(int(width));
        RegisterIndex reg = width == OperandWidth::Default  ? local_register(0)
                            : width == OperandWidth::Wide16 ? -129
                                                            : -32769;
        for(auto [opcode, bad_arg]: {std::pair{Bytecode::ForPrepRange1, 1},
                                     std::pair{Bytecode::ForPrepRange2, 2},
                                     std::pair{Bytecode::ForPrepRange3, 3},
                                     std::pair{Bytecode::ForPrepRange3, 0}})
        {
            SCOPED_TRACE(bytecode_name(opcode));
            SCOPED_TRACE(bad_arg);
            auto builder = make_cell_test_builder(context, 0);
            {
                CodeObjectBuilder::TemporaryReg slots(builder,
                                                      uint32_t(-reg) + 3);
            }
            CodeObject *code = builder.finalize().value();
            code->constant_table.emplace_back(context.vm().get_range_builtin());
            append_wide(code, Bytecode::Wide32, Bytecode::LdaConstant, {0});
            append_wide(code, Bytecode::Wide32, Bytecode::Star, {reg});
            for(int i = 1; i <= 3; ++i)
            {
                if(i == bad_arg)
                {
                    code->code.push_back(uint8_t(Bytecode::LdaNone));
                    append_wide(code, Bytecode::Wide32, Bytecode::Star,
                                {reg - i});
                }
                else
                    append_wide(code, Bytecode::Wide32, Bytecode::MovSmi,
                                {reg - i, 0});
            }
            uint32_t start = uint32_t(code->code.size());
            if(width == OperandWidth::Default)
                code->code.insert(code->code.end(),
                                  {uint8_t(opcode), uint8_t(reg), 0, 0});
            else
                append_wide(code,
                            width == OperandWidth::Wide16 ? Bytecode::Wide16
                                                          : Bytecode::Wide32,
                            opcode, {reg, 0});
            code->code.push_back(uint8_t(Bytecode::Return));
            // Only the opcode or prefix byte is protected, never the next PC.
            code->exception_table.push_back(
                {start, start + 1, uint32_t(code->code.size())});
            append_wide(code, Bytecode::Wide32,
                        Bytecode::DrainActiveExceptionInto,
                        {local_register(0)});
            append_wide(code, Bytecode::Wide32, Bytecode::Ldar,
                        {local_register(0)});
            code->code.push_back(uint8_t(Bytecode::Return));
            code->source_offsets.resize(code->code.size());
            Value error = thread->run_clovervm_code_object(code);
            ASSERT_TRUE(has_native_layout<ExceptionObject>(error));
            EXPECT_EQ(thread->class_for_builtin_name(bad_arg ? L"TypeError"
                                                             : L"ValueError"),
                      thread->class_of_value(error));
        }
    }
}

TEST(Interpreter, wide_local_and_cell_transfers)
{
    test::VmTestContext context;
    std::wstring source = L"def run():\n" + wide_local_padding() + LR"(
    local = 42
    captured = local
    def read():
        return captured
    assert read() == captured == 42
    del local
    del captured
run()
run
)";
    expect_wide_instructions(context.run_file(source.c_str()),
                             {Bytecode::DelLocal, Bytecode::MakeCell,
                              Bytecode::StoreCell, Bytecode::LoadCellChecked,
                              Bytecode::DelCell});
}

TEST(Interpreter, wide_checked_locals_and_cells_report_the_deleted_name)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    for(Bytecode opcode: {Bytecode::LoadLocalChecked, Bytecode::DelLocal,
                          Bytecode::LoadCellChecked, Bytecode::DelCell})
    {
        SCOPED_TRACE(bytecode_name(opcode));
        // Reach Wide32 without compiling 32768 local assignments.
        auto builder = make_cell_test_builder(context, 0);
        Scope *scope = builder.get_local_scope_ptr();
        scope->reserve_empty_slots(thread, 32768);
        RegisterIndex slot = register_for_scope_slot(
            scope->register_slot_index_for_write(
                thread, interned_string(thread, L"target")),
            builder.n_parameters());
        builder.emit_mov_smi(0, slot, 42).value();
        if(opcode == Bytecode::LoadCellChecked || opcode == Bytecode::DelCell)
        {
            builder.emit_load_local_checked(0, slot).value();
            builder.emit_del_local(0, slot).value();
            builder.emit_make_cell(0, slot).value();
            builder.emit_store_cell(0, slot).value();
            builder.emit_load_cell_checked(0, slot).value();
            builder.emit_del_cell(0, slot).value();
            if(opcode == Bytecode::LoadCellChecked)
                builder.emit_load_cell_checked(0, slot).value();
            else
                builder.emit_del_cell(0, slot).value();
        }
        else
        {
            builder.emit_del_local(0, slot).value();
            if(opcode == Bytecode::LoadLocalChecked)
                builder.emit_load_local_checked(0, slot).value();
            else
                builder.emit_del_local(0, slot).value();
        }
        builder.emit_return(0).value();
        ASSERT_TRUE(thread->run_clovervm_code_object(builder.finalize().value())
                        .is_exception_marker());
        expect_thread_python_error(thread, L"UnboundLocalError",
                                   L"cannot access local variable 'target' "
                                   L"where it is not associated with a value");
    }
}

TEST(Interpreter, wide_local_error_dispatches_from_the_prefix)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    auto builder = make_cell_test_builder(context, 0);
    Scope *scope = builder.get_local_scope_ptr();
    scope->reserve_empty_slots(context.thread(), 128);
    RegisterIndex slot = register_for_scope_slot(
        scope->register_slot_index_for_write(
            context.thread(), interned_string(context.thread(), L"target")),
        builder.n_parameters());
    uint32_t start = builder.emit_load_local_checked(0, slot).value();
    builder.emit_return(0).value();
    JumpTarget handler(&builder);
    // Restrict lookup to the prefix byte to distinguish it from the opcode.
    builder.add_exception_table_entry(start, start + 1, handler);
    handler.resolve().value();
    builder.emit_clear_active_exception(0).value();
    builder.emit_lda_true(0).value();
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    ASSERT_EQ(OperandWidth::Wide16, decode_instruction(*code, start).width());
    EXPECT_EQ(Value::True(), context.thread()->run_clovervm_code_object(code));
}

TEST(Interpreter, cell_opcodes_box_and_update_slots)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto builder = make_cell_test_builder(context);
    RegisterIndex local = register_for_scope_slot(
        builder.get_local_scope_ptr()->register_slot_index_for_write(
            thread, context.vm().get_or_create_interned_string_value(L"local")),
        builder.n_parameters());
    {
        CodeObjectBuilder::TemporaryReg alias(builder);
        CodeObjectBuilder::TemporaryReg results(builder, 6);

        builder.emit_lda_smi(0, 71).value();
        builder.emit_make_cell(0, parameter_register(0)).value();
        builder.emit_star(0, results[0]).value();
        builder.emit_load_cell_checked(0, parameter_register(0)).value();
        builder.emit_star(0, results[1]).value();

        builder.emit_make_cell(0, local).value();
        builder.emit_mov(0, alias[0], local).value();
        builder.emit_lda_smi(0, 42).value();
        builder.emit_store_cell(0, local).value();
        builder.emit_star(0, results[2]).value();
        builder.emit_load_cell_checked(0, alias[0]).value();
        builder.emit_star(0, results[3]).value();

        builder.emit_lda_smi(0, 91).value();
        builder.emit_del_cell(0, local).value();
        builder.emit_star(0, results[4]).value();
        builder.emit_ldar(0, alias[0]).value();
        builder.emit_star(0, results[5]).value();
        builder.emit_create_tuple(0, results[0], 6).value();
    }
    builder.emit_return(0).value();
    auto code = TValue<CodeObject>::from_oop(builder.finalize().value());
    StackRoot<TValue<Function>> function(
        thread, thread->make_object_value<Function>(
                    code, Optional<TValue<String>>::none()));

    Value result =
        thread->call_clovervm_function(function.value(), Value::from_smi(13));
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *tuple = native_cast<Tuple>(result);
    ASSERT_EQ(6u, tuple->size());
    EXPECT_EQ(Value::from_smi(71), tuple->item_unchecked(0));
    EXPECT_EQ(Value::from_smi(13), tuple->item_unchecked(1));
    EXPECT_EQ(Value::from_smi(42), tuple->item_unchecked(2));
    EXPECT_EQ(Value::from_smi(42), tuple->item_unchecked(3));
    EXPECT_EQ(Value::from_smi(91), tuple->item_unchecked(4));
    ASSERT_TRUE(has_native_layout<Cell>(tuple->item_unchecked(5)));
    EXPECT_EQ(Value::not_present(),
              native_cast<Cell>(tuple->item_unchecked(5))->value());
}

TEST(Interpreter, checked_cell_opcodes_report_the_binding_scope)
{
    enum class Binding
    {
        OwnLocal,
        FreeVar,
        WideFreeVar,
        OwnLocalAfterFreeVar,
    };
    for(Bytecode opcode: {Bytecode::LoadCellChecked, Bytecode::DelCell})
    {
        SCOPED_TRACE(bytecode_name(opcode));
        for(Binding binding:
            {Binding::OwnLocal, Binding::FreeVar, Binding::WideFreeVar,
             Binding::OwnLocalAfterFreeVar})
        {
            SCOPED_TRACE(static_cast<int>(binding));
            bool is_free =
                binding == Binding::FreeVar || binding == Binding::WideFreeVar;
            test::VmTestContext context;
            ThreadState *thread = context.thread();
            ThreadState::ActivationScope activation(thread);
            auto builder = make_cell_test_builder(context);
            Scope *scope = builder.get_local_scope_ptr();
            if(binding == Binding::OwnLocalAfterFreeVar)
            {
                scope->register_slot_index_for_write(
                    thread, context.vm().get_or_create_interned_string_value(
                                L"unused_free"));
            }
            uint32_t n_free = binding == Binding::WideFreeVar ? 129 : 1;
            if(is_free)
                scope->reserve_empty_slots(thread, n_free - 1);
            RegisterIndex slot = register_for_scope_slot(
                scope->register_slot_index_for_write(
                    thread,
                    context.vm().get_or_create_interned_string_value(L"x")),
                builder.n_parameters());
            StackRoot<TValue<Cell>> cell(
                thread, thread->make_object_value<Cell>(Value::not_present()));
            StackRoot<Optional<TValue<Tuple>>> closure(
                thread, Optional<TValue<Tuple>>::none());
            if(binding != Binding::OwnLocal)
            {
                builder.set_n_freevars(n_free);
                StackRoot<TValue<Tuple>> cells(
                    thread, thread->make_object_value<Tuple>(n_free));
                for(uint32_t i = 0; i < n_free; ++i)
                    cells.extract()->initialize_item_unchecked(
                        thread, i, cell.raw_value());
                closure = Optional<TValue<Tuple>>::some(cells.value());
            }
            if(is_free)
                builder.emit_copy_free_vars(0).value();
            else
                builder.emit_make_cell(0, slot).value();
            if(opcode == Bytecode::LoadCellChecked)
                builder.emit_load_cell_checked(0, slot).value();
            else
                builder.emit_del_cell(0, slot).value();
            builder.emit_return(0).value();
            TValue<CodeObject> code =
                TValue<CodeObject>::from_oop(builder.finalize().value());
            StackRoot<TValue<Function>> function(
                thread, thread->make_object_value<Function>(
                            code, Optional<TValue<String>>::none(),
                            Optional<TValue<Tuple>>::none(), closure.value()));

            EXPECT_EQ(Value::exception_marker(),
                      thread->call_clovervm_function(function.value(),
                                                     cell.raw_value()));
            if(is_free)
            {
                expect_thread_python_error(
                    thread, L"NameError",
                    L"cannot access free variable 'x' where it is not "
                    L"associated with a value in enclosing scope");
            }
            else
            {
                expect_thread_python_error(
                    thread, L"UnboundLocalError",
                    L"cannot access local variable 'x' where it is not "
                    L"associated with a value");
            }
        }
    }
}

namespace
{
    class WideOperands : public testing::TestWithParam<Bytecode>
    {
    protected:
        test::VmTestContext context;
        ThreadState::ActivationScope activation{context.thread()};
        const RegisterIndex first =
            GetParam() == Bytecode::Wide16 ? -129 : -32769;
        const int32_t index = GetParam() == Bytecode::Wide16 ? 256 : 65536;
        CodeObject *code = nullptr;

        void SetUp() override
        {
            auto builder = make_cell_test_builder(context, 0);
            {
                // Reserve a method pair and two 256-argument windows.
                CodeObjectBuilder::TemporaryReg slots(builder,
                                                      uint32_t(-first) + 514);
            }
            code = builder.finalize().value();
        }

        void emit(Bytecode opcode, std::initializer_list<int32_t> operands)
        {
            append_wide(code, GetParam(), opcode, operands);
        }

        void emit_special_method(Bytecode opcode, const wchar_t *name)
        {
            ThreadState *thread = context.thread();
            auto &constants = code->constant_table;
            auto &caches = code->inline_caches.operator_caches;
            if(caches.empty())
            {
                caches.resize(index);
                constants.resize(index, Member<Value>(Value::None()));
                constants.emplace_back(Value::from_oop(
                    thread->class_for_builtin_name(L"IndexError")));
                constants.emplace_back(
                    interned_string(thread, L"missing hook").raw_value());
            }
            int32_t method = int32_t(constants.size());
            constants.emplace_back(interned_string(thread, name).raw_value());
            int32_t cache = int32_t(caches.size());
            caches.emplace_back();
            emit(opcode, {first, method, cache, index, index + 1});
        }

        void finish()
        {
            code->code.push_back(uint8_t(Bytecode::Return));
            code->source_offsets.resize(code->code.size());
        }

        Value run()
        {
            finish();
            return context.thread()->run_clovervm_code_object(code);
        }
    };
}  // namespace

INSTANTIATE_TEST_SUITE_P(Interpreter, WideOperands,
                         testing::Values(Bytecode::Wide16, Bytecode::Wide32));

TEST_P(WideOperands, conversions_resume_at_the_next_instruction)
{
    emit(Bytecode::CreateList, {first, 0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::LdaSmi, {17});
    emit(Bytecode::ListAppend, {first});
    emit(Bytecode::ToExactList, {first});
    emit(Bytecode::Star, {first - 1});
    emit(Bytecode::ToExactTuple, {first - 1});
    emit(Bytecode::Star, {first - 2});
    emit(Bytecode::ToExactTuple, {first - 2});
    emit(Bytecode::ListExtend, {first});
    emit(Bytecode::ToExactList, {first - 2});
    emit(Bytecode::ListExtend, {first});
    // A string takes the iterable helper rather than either direct copy path.
    code->constant_table.emplace_back(
        context.vm().get_or_create_interned_string_value(L"x").raw_value());
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::ListExtend, {first});
    emit(Bytecode::ListToTuple, {first});
    emit(Bytecode::Ldar, {first});
    Value result = run();
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *tuple = native_cast<Tuple>(result);
    ASSERT_EQ(4u, tuple->size());
    for(size_t i = 0; i < 3; ++i)
        EXPECT_EQ(Value::from_smi(17), tuple->item_unchecked(i));
    EXPECT_EQ(L"x",
              cl_test_string_to_wstring(TValue<String>::from_value_assumed(
                  tuple->item_unchecked(3))));
}

TEST(Interpreter, wide_slice_operands_reach_getitem)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class Bag:
    def __getitem__(self, key):
        return key.start, key.stop, key.step
def read(bag):
)" + wide_local_padding() +
                          LR"(
    return bag[3:5], bag[3:9:-2]
assert read(Bag()) == ((3, 5, None), (3, 9, -2))
read
)";
    expect_wide_instructions(
        context.run_file(source.c_str()),
        {Bytecode::CreateBinarySlice, Bytecode::CreateTernarySlice});
}

TEST_P(WideOperands, string_keyed_dict_operations)
{
    code->constant_table.emplace_back(
        context.vm().get_or_create_interned_string_value(L"key").raw_value());
    emit(Bytecode::CreateDict, {first, 0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first - 1});
    emit(Bytecode::MovSmi, {first - 2, 91});
    emit(Bytecode::DictTryStringKeyedInsertIfAbsent,
         {first, first - 1, first - 2, first - 3});
    emit(Bytecode::MovSmi, {first - 2, 72});
    emit(Bytecode::DictTryStringKeyedSetDefault,
         {first, first - 1, first - 2, first - 4});
    emit(Bytecode::DictTryStringKeyedPop, {first, first - 1, first - 5});
    emit(Bytecode::Star, {first - 6});
    emit(Bytecode::CreateTuple, {first - 3, 4});
    Value result = run();
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *values = native_cast<Tuple>(result);
    ASSERT_EQ(4u, values->size());
    EXPECT_EQ(Value::True(), values->item_unchecked(0));
    EXPECT_EQ(Value::from_smi(91), values->item_unchecked(1));
    EXPECT_EQ(Value::from_smi(91), values->item_unchecked(2));
    EXPECT_EQ(Value::from_smi(TrustedDictBytecodeAccess::PopStringHit),
              values->item_unchecked(3));
}

TEST_P(WideOperands, general_dict_probes_and_mutations)
{
    RegisterIndex dict = first, generation = first - 1, bucket = first - 2,
                  tombstone = first - 3, hash = first - 4, key = first - 5,
                  value = first - 6, entry = first - 7;
    emit(Bytecode::CreateDict, {first, 0});
    emit(Bytecode::Star, {dict});
    emit(Bytecode::DictPromoteStringKeyed, {dict});
    emit(Bytecode::MovSmi, {tombstone, -1});
    // Consecutive small integer keys hash to distinct buckets across growth.
    for(int32_t i = 0; i < 20; ++i)
    {
        emit(Bytecode::DictResizeForInsert, {dict});
        emit(Bytecode::MovSmi, {key, i});
        emit(Bytecode::MovSmi, {value, i + 100});
        emit(Bytecode::MovSmi, {hash, i});
        emit(Bytecode::Ldar, {hash});
        emit(Bytecode::DictProbeStart, {dict, generation, bucket});
        emit(Bytecode::DictProbeForInsert, {dict, bucket});
        emit(Bytecode::Star, {local_register(0)});
        emit(Bytecode::DictInsertNew,
             {dict, bucket, tombstone, hash, key, value});
    }
    emit(Bytecode::Ldar, {hash});
    emit(Bytecode::DictProbeStart, {dict, generation, bucket});
    emit(Bytecode::DictProbeForLookup, {dict, bucket});
    emit(Bytecode::Star, {entry});
    emit(Bytecode::DictEntryKey, {dict});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::DictEntryStillMatches,
         {dict, generation, bucket, entry, key});
    emit(Bytecode::Star, {local_register(2)});
    emit(Bytecode::MovSmi, {value, 777});
    emit(Bytecode::DictOverwriteEntry, {dict, entry, value});
    emit(Bytecode::Ldar, {entry});
    emit(Bytecode::DictEntryValue, {dict});
    emit(Bytecode::Star, {local_register(3)});
    emit(Bytecode::DictDeleteEntry, {dict, bucket});
    emit(Bytecode::Ldar, {bucket});
    emit(Bytecode::DictProbeAdvance, {dict});
    emit(Bytecode::Star, {local_register(4)});
    emit(Bytecode::MovSmi, {entry, 0});
    emit(Bytecode::DictNextEntry, {dict, entry, first - 8});
    emit(Bytecode::Mov, {local_register(5), first - 9});
    emit(Bytecode::Mov, {local_register(6), dict});
    emit(Bytecode::CreateTuple, {local_register(0), 7});
    Value result = run();
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *values = native_cast<Tuple>(result);
    ASSERT_EQ(7u, values->size());
    EXPECT_EQ(Value::from_smi(TrustedDictBytecodeAccess::InsertProbeEmpty),
              values->item_unchecked(0));
    EXPECT_EQ(Value::from_smi(19), values->item_unchecked(1));
    EXPECT_EQ(Value::True(), values->item_unchecked(2));
    EXPECT_EQ(Value::from_smi(777), values->item_unchecked(3));
    EXPECT_EQ(Value::from_smi(20), values->item_unchecked(4));
    EXPECT_EQ(Value::from_smi(100), values->item_unchecked(5));
    EXPECT_EQ(19u, native_cast<Dict>(values->item_unchecked(6))->size());
}

TEST(Interpreter, wide_range_loops_preserve_arguments_on_fallback)
{
    test::VmTestContext context;
    std::wstring source = L"def loops(values):\n" + wide_local_padding() + LR"(
    seen = []
    for i in range(1):
        seen.append(i)
    for i in range(5, 6):
        seen.append(i)
    for i in range(5, 3, -2):
        seen.append(i)
    for i in values:
        seen.append(i)
    return seen
assert loops(range(8, 9)) == [0, 5, 5, 8]
def range(*args):
    return [args]
assert loops([]) == [(1,), (5, 6), (5, 3, -2)]
loops
)";
    expect_wide_instructions(context.run_file(source.c_str()),
                             {Bytecode::ForPrepRange1, Bytecode::ForPrepRange2,
                              Bytecode::ForPrepRange3, Bytecode::ForIterRange1,
                              Bytecode::ForIterRangeStep});
}

TEST_P(WideOperands, jump_if_equal_smi_scales_only_the_immediate)
{
    int32_t low = GetParam() == Bytecode::Wide16 ? INT16_MIN : INT32_MIN;
    int32_t high = GetParam() == Bytecode::Wide16 ? INT16_MAX : INT32_MAX;
    emit(Bytecode::LdaSmi, {high});
    emit(Bytecode::JumpIfEqualSmi, {high, 1});
    code->code.push_back(uint8_t(Bytecode::Return));
    // A truncated comparison would confuse the maximum with -1.
    emit(Bytecode::LdaSmi, {-1});
    emit(Bytecode::JumpIfEqualSmi, {high, 3});
    code->code.insert(code->code.end(), {uint8_t(Bytecode::Jump), 1, 0,
                                         uint8_t(Bytecode::Return)});
    emit(Bytecode::LdaSmi, {low});
    // Jump past a return, then branch backwards to it on an exact match.
    code->code.insert(code->code.end(), {uint8_t(Bytecode::Jump), 1, 0,
                                         uint8_t(Bytecode::Return)});
    int32_t length = GetParam() == Bytecode::Wide16 ? 6 : 8;
    emit(Bytecode::JumpIfEqualSmi, {low, -length - 1});
    code->code.push_back(uint8_t(Bytecode::LdaNone));
    EXPECT_EQ(Value::from_smi(low), run());
}

TEST(Interpreter, generated_calls_preserve_argument_counts_across_256)
{
    for(int count: {255, 256, 257})
    {
        SCOPED_TRACE(count);
        test::VmTestContext context;
        std::wstring positional = L"7";
        std::wstring keywords = L"k0=8";
        for(int i = 1; i < count; ++i)
        {
            positional += L", 9";
            keywords += L", k" + std::to_wstring(i) + L"=10";
        }
        std::wstring source = LR"(
def collect(*args, **kwargs):
    assert args[0] == 7 and args[-1] == 9
    if kwargs:
        assert kwargs["k0"] == 8 and kwargs["k" + str(len(kwargs) - 1)] == 10
    return len(args), len(kwargs)
class C:
    def collect(self, *args, **kwargs):
        assert self is obj
        return collect(*args, **kwargs)
obj = C()
def run():
)";
        std::wstring n = std::to_wstring(count);
        for(std::wstring target: {L"collect", L"obj.collect"})
        {
            std::wstring call = L"    assert " + target + L"(" + positional;
            source += call + L") == (" + n + L", 0)\n";
            source +=
                call + L", " + keywords + L") == (" + n + L", " + n + L")\n";
        }
        source += L"    return 42\nrun()\nrun()\n";
        EXPECT_EQ(Value::from_smi(42), context.run_file(source.c_str()));
    }
}

TEST(Interpreter, generated_expanded_calls_with_distant_registers)
{
    for(int padding: {128, 32768})
    {
        SCOPED_TRACE(padding);
        test::VmTestContext context;
        std::wstring source = LR"(
def f(a, *, b, c):
    return a + b + c
class C:
    def f(self, a, *, b, c):
        return self.x + a + b + c
class Hook:
    def __get__(self, obj, owner):
        return f
class Callable:
    __call__ = Hook()
obj = C()
obj.x = 1
indirect = Callable()
def run():
    args = (10,)
    kw = {"c": 12}
    values = [)";
        // Keep earlier list elements live so the calls need distant
        // temporaries.
        for(int i = 0; i < padding; ++i)
            source += L"0,";
        source +=
            LR"((f(*args, b=20, **kw), obj.f(*args, b=20, **kw), indirect(*args, b=20, **kw))]
    return values[-1]
assert run() == (42, 43, 42)
assert run() == (42, 43, 42)
run
)";
        Value function = context.run_file(source.c_str());
        ASSERT_NO_FATAL_FAILURE(expect_wide_instructions(
            function,
            {Bytecode::CallExpanded, Bytecode::CallMethodExpanded,
             Bytecode::AddCallKeyword},
            padding == 128 ? OperandWidth::Wide16 : OperandWidth::Wide32));
        const auto &caches = native_cast<Function>(function)
                                 ->code_object.extract()
                                 ->inline_caches.expanded_call_caches;
        ASSERT_EQ(3u, caches.size());
        EXPECT_NE(nullptr, caches[0].binding_plan);
        EXPECT_NE(nullptr, caches[1].binding_plan);
        EXPECT_EQ(CallTargetGuardKind::Empty, caches[2].guard.kind);
    }
}

TEST_P(WideOperands, ordinary_calls_with_large_argument_windows)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> target(thread, context.run_file(LR"(
def collect(*args, **kwargs):
    assert args[-256] == 1 and args[-1] == 256
    if len(args) == 257:
        assert args[0] == 77
    if kwargs:
        assert kwargs["k0"] == 257 and kwargs["k255"] == 512
    return len(args) * 1000 + len(kwargs)
collect
)"));
    ASSERT_FALSE(target.value().is_exception_marker());
    constexpr int32_t count = 256;
    StackRoot<TValue<Tuple>> names(thread,
                                   thread->make_object_value<Tuple>(count));
    for(int32_t i = 0; i < count; ++i)
    {
        TValue<String> name =
            interned_string(thread, (L"k" + std::to_wstring(i)).c_str());
        names.extract()->initialize_item_unchecked(thread, i, name.raw_value());
    }
    code->constant_table.emplace_back(target.value());
    code->constant_table.resize(index, Member<Value>(Value::None()));
    code->constant_table.emplace_back(names.value().raw_value());
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::MovSmi, {first - 1, 77});
    for(int32_t i = 0; i < 2 * count; ++i)
        emit(Bytecode::MovSmi, {first - 2 - i, i + 1});
    auto &positional = code->inline_caches.function_call_caches;
    auto &keyword = code->inline_caches.keyword_call_caches;
    positional.resize(index + 2);
    keyword.resize(index + 2);
    RegisterIndex args = first - 2;
    RegisterIndex keywords = args - count;
    emit(Bytecode::CallPositional, {first, args, count, index});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::CallMethodPositional, {first, count, index + 1});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::CallKeyword,
         {first, args, count, keywords, count, index, index});
    emit(Bytecode::Star, {local_register(2)});
    emit(Bytecode::CallMethodKeyword,
         {first, count, keywords, count, index, index + 1});
    emit(Bytecode::Star, {local_register(3)});
    emit(Bytecode::CreateTuple, {local_register(0), 4});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(4u, values->size());
        int i = 0;
        for(int value: {256000, 257000, 256256, 257256})
            EXPECT_EQ(Value::from_smi(value), values->item_unchecked(i++));
    }
    for(int i = 0; i < 2; ++i)
    {
        EXPECT_EQ(CallTargetGuardKind::ExactCallable,
                  positional[index + i].guard.kind);
        EXPECT_EQ(CallTargetGuardKind::ExactCallable,
                  keyword[index + i].guard.kind);
        EXPECT_EQ(count + i, positional[index + i].n_args);
        EXPECT_EQ(count + i, keyword[index + i].n_pos_args);
        EXPECT_EQ(count, keyword[index + i].n_kw_args);
    }
}

TEST(Interpreter, wide_calls_with_callable_instances_and_descriptor_reentry)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class Callable:
    def __call__(self, x, k=0):
        return x * 10 + k
def target(x, k=0):
    return x * 10 + k
class Hook:
    def __get__(self, obj, owner):
        return target
class Indirect:
    __call__ = Hook()
class Holder: pass
def run(fn, obj):
)" + wide_local_padding() +
                          LR"(
    return fn(4), obj.fn(4), fn(4, k=2), obj.fn(4, k=2)
obj = Holder()
)";
    for(auto [name, guard]:
        {std::pair{L"Callable", CallTargetGuardKind::ReceiverShape},
         std::pair{L"Indirect", CallTargetGuardKind::Empty}})
    {
        SCOPED_TRACE(int(guard));
        std::wstring program = source + L"fn = " + name + LR"(()
obj.fn = fn
assert run(fn, obj) == (40, 40, 42, 42)
assert run(fn, obj) == (40, 40, 42, 42)
run
)";
        Value function = context.run_file(program.c_str());
        ASSERT_NO_FATAL_FAILURE(expect_wide_instructions(
            function, {Bytecode::CallPositional, Bytecode::CallMethodPositional,
                       Bytecode::CallKeyword, Bytecode::CallMethodKeyword}));
        const auto &caches = native_cast<Function>(function)
                                 ->code_object.extract()
                                 ->inline_caches;
        ASSERT_EQ(2u, caches.function_call_caches.size());
        ASSERT_EQ(2u, caches.keyword_call_caches.size());
        for(const auto &cache: caches.function_call_caches)
            EXPECT_EQ(guard, cache.guard.kind);
        for(const auto &cache: caches.keyword_call_caches)
            EXPECT_EQ(guard, cache.guard.kind);
    }
}

TEST_P(WideOperands, ordinary_calls_with_fixed_arity)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> target(thread, context.run_file(LR"(
def pair(a, b):
    return a * 10 + b
pair
)"));
    ASSERT_FALSE(target.value().is_exception_marker());
    code->constant_table.emplace_back(target.value());
    auto &caches = code->inline_caches.function_call_caches;
    caches.resize(index + 2);
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::MovSmi, {first - 1, 7});
    emit(Bytecode::MovSmi, {first - 2, 4});
    emit(Bytecode::MovSmi, {first - 3, 2});
    emit(Bytecode::CallPositional, {first, first - 2, 2, index});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::CallMethodPositional, {first, 1, index + 1});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::CreateTuple, {local_register(0), 2});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(2u, values->size());
        EXPECT_EQ(Value::from_smi(42), values->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(74), values->item_unchecked(1));
        for(int i = 0; i < 2; ++i)
        {
            EXPECT_EQ(CallTargetGuardKind::ExactCallable,
                      caches[index + i].guard.kind);
            EXPECT_EQ(
                positional_adaptation_entry(FunctionCallAdaptation::FixedArity),
                caches[index + i].adaptation_entry);
            EXPECT_EQ(FunctionCallAdaptation::FixedArity,
                      adaptation_kind(caches[index + i].adaptation_entry));
        }
    }
}

TEST(Interpreter, wide_positional_count_is_checked_during_binding)
{
    std::wstring source = L"def target(): return 0\ntarget(";
    for(int i = 0; i < 256; ++i)
        source += L"1,";
    source += L")\n";
    expect_python_error(source.c_str(), L"TypeError",
                        L"wrong number of arguments");
}

TEST(Interpreter, wide_expanded_call_rejects_non_string_keywords)
{
    std::wstring source = L"def target(**kwargs): return kwargs\ndef run():\n" +
                          wide_local_padding() +
                          L"    return target(**{1: 2})\nrun()\n";
    expect_python_error(source.c_str(), L"TypeError",
                        L"keywords must be strings");
}

TEST_P(WideOperands, special_method_arguments_and_reentry)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> receiver(thread, context.run_file(LR"(
class Hook:
    def __get__(self, obj, owner):
        return obj.three

class Receiver:
    indirect = Hook()
    def zero(self):
        return 7
    def one(self, a):
        return a
    def two(self, a, b):
        return a * 10 + b
    def three(self, a, b, c):
        return a * 100 + b * 10 + c
    def adapted(self, a, b, c, d=4):
        return a * 1000 + b * 100 + c * 10 + d
Receiver()
)"));
    ASSERT_FALSE(receiver.value().is_exception_marker());
    code->constant_table.emplace_back(receiver.value());
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    for(int i = 1; i <= 3; ++i)
        emit(Bytecode::MovSmi, {first - i, i});
    emit_special_method(Bytecode::CallSpecialMethod0, L"zero");
    emit(Bytecode::Star, {local_register(0)});
    emit_special_method(Bytecode::CallSpecialMethod1, L"one");
    emit(Bytecode::Star, {local_register(1)});
    emit_special_method(Bytecode::CallSpecialMethod2, L"two");
    emit(Bytecode::Star, {local_register(2)});
    emit_special_method(Bytecode::CallSpecialMethod3, L"three");
    emit(Bytecode::Star, {local_register(3)});
    emit_special_method(Bytecode::CallSpecialMethod3, L"adapted");
    emit(Bytecode::Star, {local_register(4)});
    emit_special_method(Bytecode::CallSpecialMethod3, L"indirect");
    emit(Bytecode::Star, {local_register(5)});
    emit(Bytecode::CreateTuple, {local_register(0), 6});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(6u, values->size());
        int i = 0;
        for(int expected: {7, 1, 12, 123, 1234, 123})
            EXPECT_EQ(Value::from_smi(expected), values->item_unchecked(i++));
        auto &caches = code->inline_caches.operator_caches;
        for(int j = 0; j < 5; ++j)
            EXPECT_NE(nullptr, caches[index + j].function);
        EXPECT_EQ(FunctionCallAdaptation::Defaultable,
                  caches[index + 4].adaptation);
    }
}

TEST_P(WideOperands, special_method_trusted_handlers)
{
    code->constant_table.emplace_back(
        context.thread()->make_object_value<Float>(7.5).raw_value());
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit_special_method(Bytecode::CallSpecialMethod0, L"__neg__");
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::MovSmi, {first - 1, 0});
    emit(Bytecode::CreateList, {first - 1, 1});
    emit(Bytecode::Star, {first});
    emit(Bytecode::MovSmi, {first - 2, 42});
    emit_special_method(Bytecode::CallSpecialMethod2, L"__setitem__");
    emit_special_method(Bytecode::CallSpecialMethod1, L"__getitem__");
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::CreateTuple, {local_register(0), 2});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = context.thread()->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(2u, values->size());
        ASSERT_TRUE(has_native_layout<Float>(values->item_unchecked(0)));
        EXPECT_DOUBLE_EQ(-7.5,
                         values->item_unchecked(0).get_ptr<Float>()->value());
        EXPECT_EQ(Value::from_smi(42), values->item_unchecked(1));
        auto &caches = code->inline_caches.operator_caches;
        for(int i = 0; i < 3; ++i)
            EXPECT_FALSE(caches[index + i].trusted_handler.is_null()) << i;
    }
}

TEST_P(WideOperands, special_method_missing_exception)
{
    emit(Bytecode::MovSmi, {first, 7});
    emit_special_method(Bytecode::CallSpecialMethod0, L"absent");
    ASSERT_TRUE(run().is_exception_marker());
    expect_thread_python_error(context.thread(), L"IndexError",
                               L"missing hook");
}

namespace
{
    class WideBinaryOperators : public WideOperands
    {
    protected:
        void SetUp() override
        {
            auto builder = make_cell_test_builder(context, 0);
            {
                CodeObjectBuilder::TemporaryReg slots(builder,
                                                      uint32_t(-first));
            }
            // Reserve scanned continuation slots before installing wide
            // bundles.
            uint32_t start =
                builder.emit_operator_smi(0, Bytecode::AddSmi, 1).value();
            code = builder.finalize().value();
            code->code.resize(start);
            code->inline_caches.operator_caches.resize(index + 10);
        }
    };
}  // namespace

INSTANTIATE_TEST_SUITE_P(Interpreter, WideBinaryOperators,
                         testing::Values(Bytecode::Wide16, Bytecode::Wide32));

TEST_P(WideBinaryOperators,
       arithmetic_dispatch_selects_ordinary_and_inplace_methods)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> receiver(thread, context.run_file(LR"(
class Probe:
    def __sub__(self, x): return x + 1
    def __isub__(self, x): return x + 2
    def __mul__(self, x): return x + 3
    def __imul__(self, x): return x + 4
    def __matmul__(self, x): return x + 5
    def __imatmul__(self, x): return x + 6
    def __truediv__(self, x): return x + 7
    def __itruediv__(self, x): return x + 8
    def __floordiv__(self, x): return x + 9
    def __ifloordiv__(self, x): return x + 10
    def __pow__(self, x): return x + 11
    def __ipow__(self, x): return x + 12
    def __lshift__(self, x): return x + 13
    def __ilshift__(self, x): return x + 14
    def __rshift__(self, x): return x + 15
    def __irshift__(self, x): return x + 16
    def __mod__(self, x): return x + 17
    def __imod__(self, x): return x + 18
    def __or__(self, x): return x + 19
    def __ior__(self, x): return x + 20
    def __and__(self, x): return x + 21
    def __iand__(self, x): return x + 22
    def __xor__(self, x): return x + 23
    def __ixor__(self, x): return x + 24
Probe()
)"));
    ASSERT_FALSE(receiver.value().is_exception_marker());
    code->constant_table.emplace_back(receiver.value());
    auto &caches = code->inline_caches.operator_caches;
    caches.resize(index + 44);
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    struct Family
    {
        Bytecode reg;
        Bytecode smi;
    };
    constexpr Family families[] = {
        {Bytecode::Sub, Bytecode::SubSmi},
        {Bytecode::Mul, Bytecode::MulSmi},
        {Bytecode::MatMul, Bytecode::Invalid},
        {Bytecode::TrueDiv, Bytecode::Invalid},
        {Bytecode::FloorDiv, Bytecode::FloorDivSmi},
        {Bytecode::BinaryPow, Bytecode::BinaryPowSmi},
        {Bytecode::LShift, Bytecode::LShiftSmi},
        {Bytecode::RShift, Bytecode::RShiftSmi},
        {Bytecode::Mod, Bytecode::ModSmi},
        {Bytecode::Or, Bytecode::OrSmi},
        {Bytecode::And, Bytecode::AndSmi},
        {Bytecode::Xor, Bytecode::XorSmi},
    };
    std::vector<int32_t> expected;
    int32_t method = 0;
    for(auto [reg, smi]: families)
    {
        // Each in-place opcode immediately follows its ordinary partner.
        for(int variant = 0; variant < 2; ++variant)
        {
            ++method;
            int32_t site = int32_t(expected.size());
            emit(Bytecode::LdaSmi, {first});
            emit(Bytecode(uint8_t(reg) + variant), {first, index + site});
            emit(Bytecode::Star, {local_register(site)});
            expected.push_back(first + method);
            if(smi == Bytecode::Invalid)
                continue;
            int32_t rhs = smi == Bytecode::LShiftSmi ? 63 : first;
            ++site;
            emit(Bytecode::Ldar, {first});
            emit(Bytecode(uint8_t(smi) + variant), {rhs, index + site});
            emit(Bytecode::Star, {local_register(site)});
            expected.push_back(rhs + method);
        }
    }
    ASSERT_EQ(44u, expected.size());
    emit(Bytecode::CreateTuple, {local_register(0), int32_t(expected.size())});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(expected.size(), values->size());
        for(size_t i = 0; i < expected.size(); ++i)
        {
            EXPECT_EQ(Value::from_smi(expected[i]), values->item_unchecked(i))
                << i;
            EXPECT_NE(nullptr, caches[index + i].function) << i;
        }
    }
}

TEST_P(WideBinaryOperators, arithmetic_smi_boundaries_and_promotion)
{
    int32_t low = GetParam() == Bytecode::Wide16 ? INT16_MIN : INT32_MIN;
    int32_t high = GetParam() == Bytecode::Wide16 ? INT16_MAX : INT32_MAX;
    struct Case
    {
        Bytecode reg;
        Bytecode smi;
        int64_t left;
        int32_t right;
        int64_t expected;
    };
    const Case cases[] = {
        {Bytecode::Sub, Bytecode::SubSmi, 1, low, 1 - int64_t(low)},
        {Bytecode::Sub, Bytecode::SubSmi, kMinSmi, high, kMinSmi - high},
        {Bytecode::Mul, Bytecode::MulSmi, 3, low, 3 * int64_t(low)},
        {Bytecode::Mul, Bytecode::MulSmi, kMinSmi, 2, kMinSmi * 2},
        {Bytecode::FloorDiv, Bytecode::FloorDivSmi, 7, low, -1},
        {Bytecode::FloorDiv, Bytecode::FloorDivSmi, kMinSmi, -1, -kMinSmi},
        {Bytecode::Mod, Bytecode::ModSmi, 7, low, low + 7},
        {Bytecode::LShift, Bytecode::LShiftSmi, 0, 63, 0},
        {Bytecode::LShift, Bytecode::LShiftSmi, 1, 62, int64_t{1} << 62},
        {Bytecode::RShift, Bytecode::RShiftSmi, -3, high, -1},
        {Bytecode::RShift, Bytecode::RShiftSmi, 7, 64, 0},
        {Bytecode::And, Bytecode::AndSmi, -1, low, low},
        {Bytecode::Or, Bytecode::OrSmi, 3, low, low + 3},
        {Bytecode::Xor, Bytecode::XorSmi, -1, high, low},
        {Bytecode::BinaryPow, Bytecode::BinaryPowSmi, 2, 10, 1024},
    };
    constexpr int32_t count = 2 * std::size(cases);
    code->inline_caches.operator_caches.resize(index + count);
    int32_t site = 0;
    for(auto [reg, smi, left, right, expected]: cases)
    {
        int32_t constant = int32_t(code->constant_table.size());
        code->constant_table.emplace_back(Value::from_smi(left));
        emit(Bytecode::LdaConstant, {constant});
        emit(Bytecode::Star, {first});
        emit(Bytecode::LdaSmi, {right});
        emit(reg, {first, index + site});
        emit(Bytecode::Star, {local_register(site)});
        ++site;
        emit(Bytecode::Ldar, {first});
        emit(smi, {right, index + site});
        emit(Bytecode::Star, {local_register(site)});
        ++site;
    }
    emit(Bytecode::CreateTuple, {local_register(0), count});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = context.thread()->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(count, values->size());
        for(int32_t i = 0; i < count; ++i)
        {
            SCOPED_TRACE(i);
            Value value = values->item_unchecked(i);
            int64_t expected = cases[i / 2].expected;
            if(expected >= kMinSmi && expected < -kMinSmi)
                EXPECT_EQ(Value::from_smi(expected), value);
            else
            {
                ASSERT_TRUE(has_native_layout<BigInt>(value));
                EXPECT_EQ(expected,
                          bigint_to_int64(context.thread(),
                                          value.get_ptr<BigInt>()->view())
                              .value());
            }
        }
    }
}

TEST_P(WideBinaryOperators, arithmetic_errors)
{
    ThreadState *thread = context.thread();
    size_t start = code->code.size();
    for(Bytecode opcode:
        {Bytecode::FloorDiv, Bytecode::FloorDivSmi, Bytecode::Mod,
         Bytecode::ModSmi, Bytecode::TrueDiv, Bytecode::LShift,
         Bytecode::RShift, Bytecode::RShiftSmi})
    {
        SCOPED_TRACE(bytecode_name(opcode));
        bool shift = opcode == Bytecode::LShift || opcode == Bytecode::RShift ||
                     opcode == Bytecode::RShiftSmi;
        int32_t rhs = shift ? first : 0;
        code->code.resize(start);
        if(bytecode_info(opcode).format ==
           BytecodeFormat::SmiOperatorCacheWithContinuation)
        {
            emit(Bytecode::LdaSmi, {7});
            emit(opcode, {rhs, index});
        }
        else
        {
            emit(Bytecode::MovSmi, {first, 7});
            emit(Bytecode::LdaSmi, {rhs});
            emit(opcode, {first, index});
        }
        ASSERT_TRUE(run().is_exception_marker());
        expect_thread_python_error(
            thread, shift ? L"ValueError" : L"ZeroDivisionError",
            shift ? L"negative shift count" : L"division by zero");
        thread->clear_pending_exception();
    }
}

TEST(Interpreter, wide_matrix_multiply_retries_reflected_method)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class Left:
    def __imatmul__(self, other):
        self.tried = other
        return NotImplemented
    def __matmul__(self, other):
        assert self.tried is other
        return NotImplemented
class Right:
    def __rmatmul__(self, other):
        assert other.tried is self
        return 42
def multiply(left, right):
)" + wide_local_padding() +
                          LR"(
    result = left
    result @= right
    return result
assert multiply(Left(), Right()) == 42
assert multiply(Left(), Right()) == 42
multiply
)";
    expect_wide_instructions(context.run_file(source.c_str()),
                             {Bytecode::InPlaceMatMul});
}

TEST_P(WideBinaryOperators, fast_paths_skip_the_prefixed_continuation)
{
    int32_t immediate = GetParam() == Bytecode::Wide16 ? INT16_MIN : INT32_MIN;
    emit(Bytecode::MovSmi, {first, 7});
    emit(Bytecode::LdaSmi, {1});
    emit(Bytecode::Add, {first, index});
    emit(Bytecode::InPlaceAdd, {first, index + 1});
    emit(Bytecode::AddSmi, {immediate, index + 2});
    emit(Bytecode::InPlaceAddSmi, {42, index + 3});
    emit(Bytecode::Star, {local_register(0)});
    int32_t i = 0;
    for(Bytecode opcode: {Bytecode::TestEqual, Bytecode::TestNotEqual,
                          Bytecode::TestLess, Bytecode::TestLessEqual,
                          Bytecode::TestGreater, Bytecode::TestGreaterEqual})
    {
        emit(Bytecode::LdaSmi, {8});
        emit(opcode, {first, index + 4 + i});
        emit(Bytecode::Star, {local_register(1 + i)});
        ++i;
    }
    emit(Bytecode::CreateTuple, {local_register(0), 7});
    Value result = run();
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    Tuple *values = native_cast<Tuple>(result);
    ASSERT_EQ(7u, values->size());
    EXPECT_EQ(Value::from_smi(immediate + 57), values->item_unchecked(0));
    i = 1;
    for(bool expected: {false, true, true, true, false, false})
        EXPECT_EQ(expected ? Value::True() : Value::False(),
                  values->item_unchecked(i++));
}

TEST_P(WideBinaryOperators, overflow_restores_accumulator_and_uses_wide_cache)
{
    code->constant_table.emplace_back(Value::from_smi(kMinSmi));
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::AddSmi, {first, index});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::MovSmi, {first, first});
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Add, {first, index + 1});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::CreateTuple, {local_register(0), 2});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = context.thread()->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(2u, values->size());
        for(int i = 0; i < 2; ++i)
        {
            Value promoted = values->item_unchecked(i);
            ASSERT_TRUE(has_native_layout<BigInt>(promoted));
            EXPECT_EQ(kMinSmi + first,
                      bigint_to_int64(context.thread(),
                                      promoted.get_ptr<BigInt>()->view())
                          .value());
            EXPECT_FALSE(code->inline_caches.operator_caches[index + i]
                             .trusted_handler.is_null());
        }
    }
}

TEST_P(WideBinaryOperators, retry_preserves_immediate_and_reflected_operands)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> inputs(thread, context.run_file(LR"(
class Left:
    def __iadd__(self, other):
        self.tried = other
        return NotImplemented
    def __add__(self, other):
        assert self.tried == other
        if isinstance(other, int):
            return other
        return NotImplemented
    def __lt__(self, other):
        return NotImplemented

class Right:
    def __radd__(self, other):
        assert other.tried is self
        return 42
    def __gt__(self, other):
        assert other.tried is self
        return 73

(Left(), Right())
)"));
    ASSERT_TRUE(has_native_layout<Tuple>(inputs.value()));
    for(int i = 0; i < 2; ++i)
        code->constant_table.emplace_back(
            native_cast<Tuple>(inputs.value())->item_unchecked(i));
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::InPlaceAddSmi, {first, index});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::LdaConstant, {1});
    emit(Bytecode::InPlaceAdd, {first, index + 1});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::LdaConstant, {1});
    emit(Bytecode::TestLess, {first, index + 2});
    emit(Bytecode::Star, {local_register(2)});
    emit(Bytecode::CreateTuple, {local_register(0), 3});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        ASSERT_EQ(3u, values->size());
        EXPECT_EQ(Value::from_smi(first), values->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(42), values->item_unchecked(1));
        EXPECT_EQ(Value::from_smi(73), values->item_unchecked(2));
    }
}

TEST_P(WideBinaryOperators, exception_from_retry_after_descriptor_reentry)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> left(thread, context.run_file(LR"(
def fail(other):
    if other < -128:
        raise ValueError("wide retry")

class Hook:
    def __get__(self, obj, owner):
        return fail

class Left:
    def __iadd__(self, other):
        return NotImplemented
    __add__ = Hook()
Left()
)"));
    ASSERT_FALSE(left.value().is_exception_marker());
    code->constant_table.emplace_back(left.value());
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::InPlaceAddSmi, {first, index});
    ASSERT_TRUE(run().is_exception_marker());
    expect_thread_python_error(thread, L"ValueError", L"wide retry");
}

namespace
{
    class WideTernaryPow : public WideOperands
    {
    protected:
        void SetUp() override
        {
            auto builder = make_cell_test_builder(context, 0);
            uint32_t start;
            {
                CodeObjectBuilder::TemporaryReg slots(builder,
                                                      uint32_t(-first) + 1);
                // Reserve the scanned resume and modulus slots before replacing
                // the compact bundle with its wide counterpart.
                start = builder
                            .emit_ternary_operator(0, Bytecode::TernaryPow,
                                                   slots[0], slots[1])
                            .value();
            }
            code = builder.finalize().value();
            code->code.resize(start);
            code->inline_caches.operator_caches.resize(index + 1);
        }
    };
}  // namespace

INSTANTIATE_TEST_SUITE_P(Interpreter, WideTernaryPow,
                         testing::Values(Bytecode::Wide16, Bytecode::Wide32));

TEST_P(WideTernaryPow, modular_power_and_cached_error_in_operator_head)
{
    ThreadState *thread = context.thread();
    emit(Bytecode::MovSmi, {first, 2});
    emit(Bytecode::MovSmi, {first - 1, 10});
    code->constant_table.emplace_back(Value::from_smi(17));
    emit(Bytecode::LdaConstant, {0});
    uint32_t start = uint32_t(code->code.size());
    emit(Bytecode::TernaryPow, {first, first - 1, index});
    // int.__pow__ uses a call frame. Unwinding attributes its exception
    // to the last byte before the saved continuation.
    uint32_t continuation =
        start +
        read_bytecode_header(code->code.data() + start).layout().entry_length();
    code->code.push_back(uint8_t(Bytecode::Return));
    code->exception_table.push_back(
        {start, continuation, uint32_t(code->code.size())});
    emit(Bytecode::DrainActiveExceptionInto, {first});
    emit(Bytecode::Ldar, {first});
    finish();
    for(int pass = 0; pass < 2; ++pass)
        EXPECT_EQ(Value::from_smi(4), thread->run_clovervm_code_object(code));
    code->constant_table[0] = Value::from_smi(0);
    Value error = thread->run_clovervm_code_object(code);
    ASSERT_TRUE(has_native_layout<ExceptionObject>(error));
    EXPECT_EQ(thread->class_for_builtin_name(L"ValueError"),
              thread->class_of_value(error));
}

TEST_P(WideTernaryPow, reflected_descriptor_preserves_operands_on_retry)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> inputs(thread, context.run_file(LR"(
class Mod: pass
class Left:
    def __pow__(self, other, mod):
        mod.base = self
        mod.exponent = other
        return NotImplemented
class Hook:
    def __get__(self, obj, owner):
        assert obj is exponent
        return reflected
def reflected(other, mod):
    assert mod is modulus
    assert other is mod.base is base
    assert mod.exponent is exponent
    return 73
class Right:
    __rpow__ = Hook()
base = Left()
exponent = Right()
modulus = Mod()
(base, exponent, modulus)
)"));
    ASSERT_TRUE(has_native_layout<Tuple>(inputs.value()));
    for(int i = 0; i < 3; ++i)
        code->constant_table.emplace_back(
            native_cast<Tuple>(inputs.value())->item_unchecked(i));
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::LdaConstant, {1});
    emit(Bytecode::Star, {first - 1});
    emit(Bytecode::LdaConstant, {2});
    emit(Bytecode::TernaryPow, {first, first - 1, index});
    finish();
    for(int pass = 0; pass < 2; ++pass)
    {
        EXPECT_EQ(Value::from_smi(73), thread->run_clovervm_code_object(code));
        const auto &caches = code->inline_caches.operator_caches;
        EXPECT_NE(nullptr, caches[index].function);
        EXPECT_EQ(nullptr, caches[0].function);
    }
}

TEST_P(WideOperands, unary_smi_fast_paths_and_negation_overflow)
{
    auto &caches = code->inline_caches.operator_caches;
    caches.resize(index + 4);
    code->constant_table.emplace_back(Value::from_smi(kMinSmi));
    emit(Bytecode::LdaSmi, {13});
    emit(Bytecode::Neg, {index});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::Pos, {index + 1});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::Invert, {index + 2});
    emit(Bytecode::Star, {local_register(2)});
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Neg, {index + 3});
    emit(Bytecode::Star, {local_register(3)});
    emit(Bytecode::CreateTuple, {local_register(0), 4});
    finish();
    for(int i = 0; i < 2; ++i)
    {
        Value result = context.thread()->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        EXPECT_EQ(Value::from_smi(-13), values->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(-13), values->item_unchecked(1));
        EXPECT_EQ(Value::from_smi(12), values->item_unchecked(2));
        Value promoted = values->item_unchecked(3);
        ASSERT_TRUE(has_native_layout<BigInt>(promoted));
        EXPECT_EQ(-kMinSmi, bigint_to_int64(context.thread(),
                                            promoted.get_ptr<BigInt>()->view())
                                .value());
        for(int32_t site = 0; site < 3; ++site)
            EXPECT_TRUE(caches[index + site].trusted_handler.is_null());
        EXPECT_FALSE(caches[index + 3].trusted_handler.is_null());
    }
}

TEST(Interpreter, wide_unary_calls_resume_after_wide_cache_indices)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class Operand:
    def __neg__(self): return 11
    def __pos__(self): return 22
    def __invert__(self): return 33
def run(obj):
)";
    for(int i = 0; i < 256; ++i)
        source += L"    -1\n";
    source += LR"(
    return -obj, +obj, ~obj
obj = Operand()
assert run(obj) == (11, 22, 33)
assert run(obj) == (11, 22, 33)
run
)";
    Value function = context.run_file(source.c_str());
    ASSERT_NO_FATAL_FAILURE(expect_wide_instructions(
        function, {Bytecode::Neg, Bytecode::Pos, Bytecode::Invert}));
    const auto &caches = native_cast<Function>(function)
                             ->code_object.extract()
                             ->inline_caches.operator_caches;
    ASSERT_EQ(259u, caches.size());
    for(int i = 0; i < 3; ++i)
    {
        EXPECT_NE(nullptr, caches[256 + i].function);
        EXPECT_EQ(nullptr, caches[i].function);
    }
}

TEST_P(WideOperands, unary_error_dispatches_from_the_prefix)
{
    code->inline_caches.operator_caches.resize(index + 1);
    code->code.push_back(uint8_t(Bytecode::LdaNone));
    uint32_t start = uint32_t(code->code.size());
    emit(Bytecode::Invert, {index});
    code->code.push_back(uint8_t(Bytecode::Return));
    code->exception_table.push_back(
        {start, start + 1, uint32_t(code->code.size())});
    emit(Bytecode::DrainActiveExceptionInto, {first});
    emit(Bytecode::Ldar, {first});
    Value error = run();
    ASSERT_TRUE(has_native_layout<ExceptionObject>(error));
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              context.thread()->class_of_value(error));
}

TEST_P(WideOperands, item_and_membership_sites_use_wide_operator_caches)
{
    RegisterIndex receiver = first, key = first - 1, value = first - 2;
    auto &caches = code->inline_caches.operator_caches;
    caches.resize(index + 5);
    emit(Bytecode::MovSmi, {first - 3, 1});
    emit(Bytecode::MovSmi, {first - 4, 7});
    emit(Bytecode::CreateList, {first - 3, 2});
    emit(Bytecode::Star, {receiver});
    emit(Bytecode::MovSmi, {key, 0});
    emit(Bytecode::MovSmi, {value, 42});
    emit(Bytecode::Ldar, {key});
    emit(Bytecode::SetItem, {receiver, value, index});
    emit(Bytecode::Ldar, {key});
    emit(Bytecode::GetItem, {receiver, index + 1});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::Ldar, {receiver});
    emit(Bytecode::Contains, {value, index + 2});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::Ldar, {key});
    emit(Bytecode::DelItem, {receiver, index + 3});
    emit(Bytecode::GetItemFrom, {receiver, key, index + 4});
    emit(Bytecode::Star, {local_register(2)});
    emit(Bytecode::CreateTuple, {local_register(0), 3});
    finish();
    for(int i = 0; i < 2; ++i)
    {
        Value result = context.thread()->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        EXPECT_EQ(Value::from_smi(42), values->item_unchecked(0));
        EXPECT_EQ(Value::True(), values->item_unchecked(1));
        EXPECT_EQ(Value::from_smi(7), values->item_unchecked(2));
        for(int32_t site = 0; site < 5; ++site)
        {
            SCOPED_TRACE(site);
            EXPECT_NE(nullptr,
                      caches[index + site].operand_lookup_validity_cells[0]);
            EXPECT_EQ(nullptr, caches[site].operand_lookup_validity_cells[0]);
        }
    }
}

TEST(Interpreter, wide_item_and_membership_calls_resume_after_reentry)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class Bag:
    def __setitem__(self, key, value):
        self.saved = key + value
    def __getitem__(self, key):
        return self.saved + key
    def __contains__(self, needle):
        return self.saved == needle
    def __delitem__(self, key):
        self.saved = -key
def run(obj):
)" + wide_local_padding() +
                          LR"(
    bag = obj
    key = 9
    bag[key] = 3
    found = 12 in bag
    before = bag[key]
    del bag[4]
    return found, before, bag[5]
bag = Bag()
assert run(bag) == (True, 21, 1)
assert run(bag) == (True, 21, 1)
run
)";
    Value function = context.run_file(source.c_str());
    ASSERT_NO_FATAL_FAILURE(expect_wide_instructions(
        function, {Bytecode::SetItem, Bytecode::Contains, Bytecode::GetItemFrom,
                   Bytecode::DelItem, Bytecode::GetItem}));
    const auto &caches = native_cast<Function>(function)
                             ->code_object.extract()
                             ->inline_caches.operator_caches;
    // The membership result can also have a truth conversion site.
    size_t cached_calls = 0;
    for(const auto &cache: caches)
        cached_calls += cache.function != nullptr;
    EXPECT_EQ(5u, cached_calls);
}

TEST_P(WideOperands, item_exception_dispatches_from_the_prefix)
{
    code->inline_caches.operator_caches.resize(index + 1);
    emit(Bytecode::CreateList, {first, 0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::MovSmi, {first - 1, 0});
    uint32_t start = uint32_t(code->code.size());
    emit(Bytecode::GetItemFrom, {first, first - 1, index});
    code->code.push_back(uint8_t(Bytecode::Return));
    code->exception_table.push_back(
        {start, start + 1, uint32_t(code->code.size())});
    emit(Bytecode::DrainActiveExceptionInto, {first - 2});
    emit(Bytecode::Ldar, {first - 2});
    finish();
    for(int i = 0; i < 2; ++i)
    {
        Value error = context.thread()->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<ExceptionObject>(error));
        EXPECT_EQ(context.thread()->class_for_builtin_name(L"IndexError"),
                  context.thread()->class_of_value(error));
    }
}

TEST_P(WideOperands, attribute_store_load_and_delete_replay_cached_plans)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> base(thread, context.run_file(L"class C: pass\nC()\n"));
    ASSERT_TRUE(has_native_layout<Instance>(base.value()));
    code->constant_table.emplace_back(base.value());
    code->constant_table.resize(index, Member<Value>(Value::None()));
    code->constant_table.emplace_back(
        interned_string(thread, L"x").raw_value());
    auto &reads = code->inline_caches.attribute_read_caches;
    auto &writes = code->inline_caches.attribute_mutation_caches;
    reads.resize(index + 1);
    writes.resize(index + 2);
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::LdaSmi, {42});
    emit(Bytecode::StoreAttr, {first, index, index});
    emit(Bytecode::LoadAttr, {first, index, index});
    emit(Bytecode::Star, {first - 1});
    emit(Bytecode::DelAttr, {first, index, index + 1});
    emit(Bytecode::Ldar, {first - 1});
    finish();
    for(int i = 0; i < 2; ++i)
    {
        EXPECT_EQ(Value::from_smi(42), thread->run_clovervm_code_object(code));
        EXPECT_TRUE(
            load_attr(thread, base.value(), interned_string(thread, L"x"))
                .is_not_present());
        EXPECT_TRUE(writes[index].matches(base.value()));
        EXPECT_NE(nullptr, reads[index].receiver_shape);
        EXPECT_NE(nullptr, writes[index + 1].receiver_shape);
        EXPECT_EQ(nullptr, reads[0].receiver_shape);
        EXPECT_EQ(nullptr, writes[0].receiver_shape);
        EXPECT_EQ(nullptr, writes[1].receiver_shape);
    }
}

TEST(Interpreter, wide_attribute_descriptor_mutations_and_getter_returns)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class Descriptor:
    def __get__(self, obj, owner):
        return obj.saved
    def __set__(self, obj, value):
        obj.saved = value + 1
    def __delete__(self, obj):
        obj.saved = 0
class C:
    x = Descriptor()
def update(receiver):
)" + wide_local_padding() +
                          LR"(
    obj = receiver
    obj.x = 41
    result = obj.x
    del obj.x
    return result, obj.saved
obj = C()
assert update(obj) == (42, 0)
assert update(obj) == (42, 0)
update
)";
    expect_wide_instructions(
        context.run_file(source.c_str()),
        {Bytecode::StoreAttr, Bytecode::LoadAttr, Bytecode::DelAttr});
}

TEST_P(WideOperands, load_method_splits_binding_and_invalidates_on_replacement)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> base(thread, context.run_file(LR"(
class C:
    def method(self):
        return 1
C()
)"));
    ASSERT_FALSE(base.value().is_exception_marker());
    TValue<String> name = interned_string(thread, L"method");
    code->constant_table.emplace_back(base.value());
    code->constant_table.resize(index, Member<Value>(Value::None()));
    code->constant_table.emplace_back(name.raw_value());
    auto &reads = code->inline_caches.attribute_read_caches;
    reads.resize(index + 1);
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::LoadMethod, {first, index, index, first - 1});
    emit(Bytecode::Ldar, {first - 2});
    emit(Bytecode::TestIs, {first});
    emit(Bytecode::Star, {first - 2});
    emit(Bytecode::CreateTuple, {first - 1, 2});
    finish();
    auto check_pair = [&](Value callable, Value bound) {
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *pair = native_cast<Tuple>(result);
        EXPECT_EQ(callable, pair->item_unchecked(0));
        EXPECT_EQ(bound, pair->item_unchecked(1));
    };
    ClassObject *cls = thread->class_of_value(base.value());
    StackRoot<Value> function(thread, cls->get_own_property(name));
    check_pair(function.value(), Value::True());
    ASSERT_TRUE(reads[index].matches(base.value()));
    check_pair(function.value(), Value::True());
    ASSERT_TRUE(thread->class_of_value(base.value())
                    ->set_own_property(thread, name, Value::from_smi(17))
                    .value());
    EXPECT_FALSE(reads[index].matches(base.value()));
    check_pair(Value::from_smi(17), Value::False());
}

TEST_P(WideOperands, property_returns_to_prefixed_finish_load_method)
{
    ThreadState *thread = context.thread();
    StackRoot<Value> base(thread, context.run_file(LR"(
class C:
    @property
    def method(self):
        return [42]
C()
)"));
    ASSERT_FALSE(base.value().is_exception_marker());
    code->constant_table.emplace_back(base.value());
    code->constant_table.emplace_back(
        interned_string(thread, L"method").raw_value());
    code->inline_caches.attribute_read_caches.resize(index + 1);
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    uint32_t start = uint32_t(code->code.size());
    emit(Bytecode::LoadMethod, {first, 1, index, first - 1});
    emit(Bytecode::Ldar, {first - 1});
    finish();
    MethodLoadReturnCheck check{
        code, start + (GetParam() == Bytecode::Wide16 ? 8u : 14u)};
    ASSERT_EQ(uint8_t(GetParam()), code->code[check.continuation_pc]);
    context.vm().set_safepoint_callback_for_testing(
        check_method_load_return_safepoint, &check);
    context.vm().start_forcing_safepoints(SafepointAction::TestPoll);
    for(int i = 0; i < 2; ++i)
    {
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<List>(result));
        EXPECT_EQ(Value::from_smi(42),
                  native_cast<List>(result)->item_unchecked(0));
    }
    context.vm().stop_forcing_safepoints();
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(2u, check.observations);
}

TEST(Interpreter, wide_method_getter_exception_reaches_caller)
{
    test::VmTestContext context;
    std::wstring source = LR"(
class C:
    @property
    def method(self):
        raise ValueError("getter failed")
def call(obj):
)" + wide_local_padding() +
                          LR"(
    try:
        obj.method()
    except ValueError as error:
        return str(error)
assert call(C()) == "getter failed"
call
)";
    expect_wide_instructions(
        context.run_file(source.c_str()),
        {Bytecode::LoadMethod, Bytecode::DrainActiveExceptionInto});
}

TEST_P(WideOperands, global_cache_indices_expand_independently_of_the_name)
{
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(L"wide_global");
    code->constant_table.emplace_back(name.raw_value());
    auto &reads = code->inline_caches.module_global_read_caches;
    auto &writes = code->inline_caches.module_global_mutation_caches;
    reads.resize(index + 2);
    writes.resize(index + 1);
    ThreadState *thread = context.thread();

    emit(Bytecode::LdaGlobal, {0, index});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::LdaSmi, {42});
    emit(Bytecode::StaGlobal, {0, index});
    emit(Bytecode::LdaSmi, {73});
    emit(Bytecode::LdaGlobalTo, {0, index + 1, first});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::Mov, {local_register(2), first});
    emit(Bytecode::CreateTuple, {local_register(0), 3});

    finish();

    // Exercise each site cold and warm, with a rebind in between.
    for(int32_t initial: {11, 19})
    {
        ASSERT_TRUE(
            code->get_defining_module()
                .extract()
                ->set_own_property(thread, name, Value::from_smi(initial))
                .value());
        Value result = thread->run_clovervm_code_object(code);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *values = native_cast<Tuple>(result);
        EXPECT_EQ(Value::from_smi(initial), values->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(73), values->item_unchecked(1));
        EXPECT_EQ(Value::from_smi(42), values->item_unchecked(2));
        EXPECT_TRUE(reads[index].matches());
        EXPECT_TRUE(reads[index + 1].matches());
        EXPECT_TRUE(writes[index].matches());
        EXPECT_FALSE(reads[0].matches());
        EXPECT_FALSE(reads[1].matches());
        EXPECT_FALSE(writes[0].matches());
    }
}

TEST_P(WideOperands, delete_invalidates_cached_global_and_reports_wide_name)
{
    code->constant_table.resize(index, Member<Value>(Value::None()));
    code->constant_table.emplace_back(
        context.vm()
            .get_or_create_interned_string_value(L"deleted_global")
            .raw_value());
    auto &reads = code->inline_caches.module_global_read_caches;
    auto &writes = code->inline_caches.module_global_mutation_caches;
    reads.resize(1);
    writes.resize(1);
    emit(Bytecode::LdaSmi, {42});
    emit(Bytecode::StaGlobal, {index, 0});
    emit(Bytecode::StaGlobal, {index, 0});
    emit(Bytecode::LdaGlobalTo, {index, 0, first});
    emit(Bytecode::DelGlobal, {index});
    emit(Bytecode::LdaGlobalTo, {index, 0, first});
    ASSERT_TRUE(run().is_exception_marker());
    expect_thread_python_error(context.thread(), L"NameError",
                               L"name 'deleted_global' is not defined");
    EXPECT_NE(nullptr, reads[0].lookup_validity_cell);
    EXPECT_NE(nullptr, writes[0].lookup_validity_cell);
    EXPECT_FALSE(reads[0].matches());
    EXPECT_FALSE(writes[0].matches());
}

TEST(Interpreter, identity_reads_the_wide_register)
{
    test::VmTestContext context;
    std::wstring source = L"def compare(x, y):\n" + wide_local_padding() + LR"(
    local = x
    return local is y, local is not y
x = []
assert compare(x, x) == (True, False)
assert compare(x, []) == (False, True)
compare
)";
    expect_wide_instructions(context.run_file(source.c_str()),
                             {Bytecode::TestIs, Bytecode::TestIsNot});
}

TEST_P(WideOperands, keyword_preparation_resumes_after_each_helper)
{
    RegisterIndex callable = first, dest = first - 1, source = first - 2,
                  key = first - 3, value = first - 4;
    code->constant_table.resize(index, Member<Value>(Value::None()));
    for(const wchar_t *name: {L"a", L"b", L"c"})
        code->constant_table.emplace_back(
            context.vm().get_or_create_interned_string_value(name).raw_value());
    code->code.push_back(uint8_t(Bytecode::LdaNone));
    emit(Bytecode::Star, {callable});
    // Exercise direct string-keyed operations, then force the general dict
    // helpers and check the result of both sequences.
    for(int32_t i = 0; i < 2; ++i)
    {
        emit(Bytecode::LdaConstant, {index});
        emit(Bytecode::Star, {key});
        emit(Bytecode::MovSmi, {value, 11});
        emit(Bytecode::CreateDict, {key, 1});
        emit(Bytecode::Star, {source});
        if(i == 1)
            emit(Bytecode::DictPromoteStringKeyed, {source});
        emit(Bytecode::Ldar, {source});
        emit(Bytecode::BuildCallKeywords, {callable, dest});
        if(i == 1)
            emit(Bytecode::DictPromoteStringKeyed, {dest});
        emit(Bytecode::LdaConstant, {index + 1});
        emit(Bytecode::Star, {key});
        emit(Bytecode::MovSmi, {value, 22});
        emit(Bytecode::CreateDict, {key, 1});
        emit(Bytecode::MergeCallKeywords, {callable, dest});
        emit(Bytecode::MovSmi, {value, 33});
        emit(Bytecode::AddCallKeyword, {callable, dest, index + 2, value});
        emit(Bytecode::Mov, {local_register(i), dest});
    }
    emit(Bytecode::CreateTuple, {local_register(0), 2});
    Value result = run();
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    for(size_t i = 0; i < 2; ++i)
    {
        Dict *dict =
            native_cast<Dict>(native_cast<Tuple>(result)->item_unchecked(i));
        ASSERT_EQ(3u, dict->size());
        int32_t j = 0;
        for(Dict::EntryView entry: *dict)
        {
            EXPECT_EQ(code->constant_table[index + j].value(), entry.key);
            EXPECT_EQ(Value::from_smi(11 * (j + 1)), entry.value);
            ++j;
        }
    }
}

TEST(Interpreter, imports_read_wide_name_indices)
{
    test::VmTestContext context;
    std::wstring source = L"def load():\n";
    for(int i = 0; i < 256; ++i)
        source += L"    x = " + std::to_wstring(1000 + i) + L"\n";
    source += L"    from sys import __name__\n    return __name__\n"
              L"assert load() == 'sys'\nload\n";
    expect_wide_instructions(context.run_file(source.c_str()),
                             {Bytecode::ImportName, Bytecode::ImportFrom});
}

TEST_P(WideOperands, prepared_frames_resume_after_each_call)
{
    auto builder = make_cell_test_builder(context, 2);
    builder.emit_ldar(0, parameter_register(1)).value();
    builder.emit_return(0).value();
    code->constant_table.resize(index, Member<Value>(Value::None()));
    code->constant_table.emplace_back(
        builder.finalize_immortal_function(&context.vm()).value().raw_value());
    emit(Bytecode::MovSmi, {first, 10});
    emit(Bytecode::MovSmi, {first - 1, 42});
    emit(Bytecode::CallPrepared, {index, first, 2});
    emit(Bytecode::Star, {local_register(0)});
    emit(Bytecode::MovSmi, {first - 1, 73});
    emit(Bytecode::CallPrepared, {index, first, 2});
    emit(Bytecode::Star, {local_register(1)});
    emit(Bytecode::CreateTuple, {local_register(0), 2});
    Value result = run();
    ASSERT_TRUE(has_native_layout<Tuple>(result));
    EXPECT_EQ(Value::from_smi(42),
              native_cast<Tuple>(result)->item_unchecked(0));
    EXPECT_EQ(Value::from_smi(73),
              native_cast<Tuple>(result)->item_unchecked(1));
}

TEST_P(WideOperands, unwind_and_drain_preserve_context_at_the_prefix)
{
    ThreadState *thread = context.thread();
    for(const wchar_t *name: {L"TypeError", L"ValueError"})
        code->constant_table.emplace_back(
            make_exception_object_with_string(
                thread,
                TValue<ClassObject>::from_oop(
                    thread->class_for_builtin_name(name)),
                L"boom")
                .raw_value());
    emit(Bytecode::LdaConstant, {0});
    emit(Bytecode::Star, {first});
    emit(Bytecode::LdaConstant, {1});
    uint32_t start = uint32_t(code->code.size());
    emit(Bytecode::RaiseUnwindWithContext, {first});
    code->exception_table.push_back(
        {start, start + 1, uint32_t(code->code.size())});
    emit(Bytecode::DrainActiveExceptionInto, {first - 1});
    emit(Bytecode::Ldar, {first - 1});
    Value result = run();
    ASSERT_FALSE(thread->has_pending_exception());
    ASSERT_EQ(code->constant_table[1].value(), result);
    EXPECT_EQ(
        code->constant_table[0].value(),
        load_attr(thread, result, interned_string(thread, L"__context__")));
}

TEST(Interpreter, wide_create_os_error_uses_the_dynamic_class_register)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    for(uint32_t padding: {128u, 32768u})
    {
        SCOPED_TRACE(padding);
        auto builder = make_cell_test_builder(context);
        {
            CodeObjectBuilder::TemporaryReg slots(builder, padding + 1);
            builder.emit_ldar(0, parameter_register(0)).value();
            builder.emit_star(0, slots[padding]).value();
            builder.emit_lda_none(0).value();
            builder.emit_create_os_error(0, slots[padding]).value();
        }
        builder.emit_return(0).value();
        TValue<Function> factory =
            builder.finalize_immortal_function(&context.vm()).value();

        for(const wchar_t *name: {L"OSError", L"FileNotFoundError"})
        {
            ClassObject *cls = thread->class_for_builtin_name(name);
            Value result =
                thread->call_clovervm_function(factory, Value::from_oop(cls));
            ASSERT_TRUE(has_native_layout<OSErrorObject>(result));
            EXPECT_EQ(cls, thread->class_of_value(result));
        }

        for(Value invalid:
            {Value::from_oop(context.vm().list_class()), Value::from_smi(42)})
        {
            Value result = thread->call_clovervm_function(factory, invalid);
            ASSERT_TRUE(result.is_exception_marker());
            expect_thread_python_error(
                thread, L"TypeError",
                L"native instance layout requires a builtin allocator");
            thread->clear_pending_exception();
        }
    }
}

TEST(Interpreter, wide_constant_loads_and_function_creation)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<TValue<Tuple>> defaults(thread,
                                      thread->make_object_value<Tuple>(1));
    defaults.extract()->initialize_item_unchecked(thread, 0,
                                                  Value::from_smi(91));
    StackRoot<TValue<Tuple>> closure(thread,
                                     thread->make_object_value<Tuple>(1));
    closure.extract()->initialize_item_unchecked(
        thread, 0,
        thread->make_object_value<Cell>(Value::from_smi(42)).raw_value());

    for(Bytecode opcode:
        {Bytecode::CreateFunction, Bytecode::CreateFunctionWithDefaults,
         Bytecode::CreateFunctionWithClosure,
         Bytecode::CreateFunctionWithDefaultsAndClosure})
    {
        SCOPED_TRACE(bytecode_name(opcode));
        bool has_defaults =
            opcode == Bytecode::CreateFunctionWithDefaults ||
            opcode == Bytecode::CreateFunctionWithDefaultsAndClosure;
        bool has_closure =
            opcode == Bytecode::CreateFunctionWithClosure ||
            opcode == Bytecode::CreateFunctionWithDefaultsAndClosure;
        auto builder = make_cell_test_builder(context);
        if(has_defaults)
        {
            builder.function_signature().first_default_slot = 0;
            builder.function_signature().default_presence_mask = 1;
        }
        if(has_closure)
        {
            builder.get_local_scope_ptr()->register_slot_index_for_write(
                thread,
                context.vm().get_or_create_interned_string_value(L"captured"));
            builder.set_n_freevars(1);
            builder.emit_copy_free_vars(0).value();
        }
        builder.emit_ldar(0, parameter_register(0)).value();
        builder.emit_return(0).value();
        CodeObject *target = builder.finalize().value();

        // Exercise the unsigned high bit and the first Wide32 constant.
        for(uint32_t index: {32768u, 65536u})
        {
            SCOPED_TRACE(index);
            auto factory = make_cell_test_builder(context, 0);
            for(uint32_t i = 0; i < index; ++i)
                factory.allocate_constant(Value::from_smi(i)).value();
            uint32_t body =
                factory.allocate_constant(Value::from_oop(target)).value();
            ASSERT_EQ(index, body);
            {
                uint32_t base = index == 32768 ? 128 : 32768;
                CodeObjectBuilder::TemporaryReg slots(factory, base + 2);
                RegisterIndex defaults_reg = slots[base];
                RegisterIndex closure_reg = slots[base + 1];
                auto load = [&](Value value, RegisterIndex reg) {
                    uint32_t constant =
                        factory.allocate_constant(value).value();
                    factory.emit_lda_constant(0, constant).value();
                    factory.emit_star(0, reg).value();
                };
                if(has_defaults)
                    load(defaults.raw_value(), defaults_reg);
                if(has_closure)
                    load(closure.raw_value(), closure_reg);
                if(has_defaults && has_closure)
                    factory
                        .emit_create_function_with_defaults_and_closure(
                            0, body, defaults_reg, closure_reg)
                        .value();
                else if(has_defaults)
                    factory
                        .emit_create_function_with_defaults(0, body,
                                                            defaults_reg)
                        .value();
                else if(has_closure)
                    factory
                        .emit_create_function_with_closure(0, body, closure_reg)
                        .value();
                else
                    factory.emit_create_function(0, body).value();
            }
            factory.emit_return(0).value();
            Value created =
                thread->run_clovervm_code_object(factory.finalize().value());
            ASSERT_TRUE(has_native_layout<Function>(created));
            StackRoot<TValue<Function>> function(
                thread, TValue<Function>::from_value_assumed(created));
            EXPECT_EQ(target, function.extract()->code_object.extract());
            ASSERT_EQ(has_closure, function.extract()->closure().has_value());
            if(has_closure)
            {
                EXPECT_EQ(closure.value(),
                          function.extract()->closure().value());
            }
            Value result =
                has_defaults ? thread->call_clovervm_function(function.value())
                             : thread->call_clovervm_function(
                                   function.value(), Value::from_smi(73));
            EXPECT_EQ(Value::from_smi(has_defaults ? 91 : 73), result);
        }
    }
}

TEST(Interpreter, closure_creation_opcodes_share_code_and_keep_distinct_cells)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto builder = make_cell_test_builder(context);
    Scope *scope = builder.get_local_scope_ptr();
    RegisterIndex first_free = register_for_scope_slot(
        scope->register_slot_index_for_write(
            thread, context.vm().get_or_create_interned_string_value(L"first")),
        builder.n_parameters());
    RegisterIndex second_free = register_for_scope_slot(
        scope->register_slot_index_for_write(
            thread,
            context.vm().get_or_create_interned_string_value(L"second")),
        builder.n_parameters());
    builder.set_n_freevars(2);
    builder.function_signature().first_default_slot = 0;
    builder.function_signature().default_presence_mask = 1;
    builder.emit_copy_free_vars(0).value();
    {
        CodeObjectBuilder::TemporaryReg results(builder, 4);
        builder.emit_star(0, results[3]).value();
        builder.emit_load_cell_checked(0, first_free).value();
        builder.emit_star(0, results[0]).value();
        builder.emit_load_cell_checked(0, second_free).value();
        builder.emit_star(0, results[1]).value();
        builder.emit_mov(0, results[2], parameter_register(0)).value();
        builder.emit_create_tuple(0, results[0], 4).value();
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    StackRoot<TValue<Tuple>> defaults(thread,
                                      thread->make_object_value<Tuple>(1));
    defaults.extract()->initialize_item_unchecked(thread, 0,
                                                  Value::from_smi(91));

    StackRoot<Value> functions[] = {{thread, Value::None()},
                                    {thread, Value::None()}};
    for(int32_t index = 0; index < 2; ++index)
    {
        StackRoot<TValue<Tuple>> closure(thread,
                                         thread->make_object_value<Tuple>(2));
        for(int32_t cell_index = 0; cell_index < 2; ++cell_index)
        {
            auto cell = thread->make_object_value<Cell>(
                Value::from_smi(10 * index + cell_index));
            closure.extract()->initialize_item_unchecked(thread, cell_index,
                                                         cell.raw_value());
        }

        CodeObjectBuilder factory(&context.vm(), nullptr,
                                  code->get_defining_module(), nullptr,
                                  code->name.value());
        uint32_t target =
            factory.allocate_constant(Value::from_oop(code)).value();
        uint32_t capture =
            factory.allocate_constant(closure.raw_value()).value();
        {
            CodeObjectBuilder::TemporaryReg closure_reg(factory);
            factory.emit_lda_constant(0, capture).value();
            factory.emit_star(0, closure_reg[0]).value();
            if(index == 0)
            {
                factory
                    .emit_create_function_with_closure(0, target,
                                                       closure_reg[0])
                    .value();
            }
            else
            {
                CodeObjectBuilder::TemporaryReg defaults_reg(factory);
                uint32_t values =
                    factory.allocate_constant(defaults.raw_value()).value();
                factory.emit_lda_constant(0, values).value();
                factory.emit_star(0, defaults_reg[0]).value();
                factory
                    .emit_create_function_with_defaults_and_closure(
                        0, target, defaults_reg[0], closure_reg[0])
                    .value();
            }
        }
        factory.emit_return(0).value();
        Value created =
            thread->run_clovervm_code_object(factory.finalize().value());
        ASSERT_TRUE(has_native_layout<Function>(created));
        functions[index] = created;
        Function *function = created.get_ptr<Function>();
        EXPECT_EQ(code, function->code_object.extract());
        ASSERT_TRUE(function->closure().has_value());
        EXPECT_EQ(closure.value(), function->closure().value());
    }

    for(int32_t index = 0; index < 2; ++index)
    {
        auto function =
            TValue<Function>::from_value_assumed(functions[index].value());
        Value result =
            index == 0
                ? thread->call_clovervm_function(function, Value::from_smi(73))
                : thread->call_clovervm_function(function);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        const Tuple *tuple = native_cast<Tuple>(result);
        ASSERT_EQ(4u, tuple->size());
        EXPECT_EQ(Value::from_smi(10 * index), tuple->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(10 * index + 1), tuple->item_unchecked(1));
        EXPECT_EQ(Value::from_smi(index == 0 ? 73 : 91),
                  tuple->item_unchecked(2));
        EXPECT_EQ(functions[index].raw_value(), tuple->item_unchecked(3));
    }
}

TEST(Interpreter,
     constructor_thunks_call_prepared_functions_with_or_without_closures)
{
    for(bool is_init: {true, false})
    {
        SCOPED_TRACE(is_init ? "__init__" : "__new__");
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        StackHeapRoot<CodeObject> module(
            thread,
            context.compile_file(
                is_init ? L"class Target:\n"
                          L"    def __init__(self, value=71): pass\n"
                          L"def invoke(): return Target()\n"
                        : L"class Target:\n"
                          L"    def __new__(cls, value=71): return cls, value\n"
                          L"def invoke(): return Target()\n"));
        ASSERT_FALSE(thread->run_clovervm_code_object(module.get())
                         .is_exception_marker());
        StackRoot<TValue<ClassObject>> cls(
            thread,
            TValue<ClassObject>::from_value_assumed(
                load_global_from_module_for_test(
                    thread, module.get(), interned_string(thread, L"Target"))));
        StackRoot<TValue<Function>> invoke(
            thread,
            TValue<Function>::from_value_assumed(
                load_global_from_module_for_test(
                    thread, module.get(), interned_string(thread, L"invoke"))));
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        ASSERT_FALSE(thread->call_clovervm_function(invoke.value())
                         .is_exception_marker());
        ASSERT_NE(nullptr, cls.extract()->current_constructor_thunk());
        CodeObject *plain_thunk =
            cls.extract()->current_constructor_thunk()->code_object.extract();

        // Exact instruction bytes for the two existing two-parameter thunks.
        std::vector<uint8_t> expected =
            is_init
                ? std::vector<uint8_t>{uint8_t(Bytecode::Enter),
                                       4,
                                       0,
                                       uint8_t(
                                           Bytecode::CreateInstanceKnownClass),
                                       0,
                                       uint8_t(Bytecode::Star0),
                                       uint8_t(Bytecode::Mov),
                                       uint8_t(-6),
                                       uint8_t(-5),
                                       uint8_t(Bytecode::Mov),
                                       uint8_t(-7),
                                       2,
                                       uint8_t(Bytecode::CallPrepared),
                                       1,
                                       uint8_t(-6),
                                       2,
                                       uint8_t(Bytecode::CheckInitReturnedNone),
                                       uint8_t(Bytecode::Ldar0),
                                       uint8_t(Bytecode::Return)}
                : std::vector<uint8_t>{uint8_t(Bytecode::Enter),
                                       2,
                                       0,
                                       uint8_t(Bytecode::LdaConstant),
                                       0,
                                       uint8_t(Bytecode::Star0),
                                       uint8_t(Bytecode::Mov),
                                       uint8_t(-6),
                                       2,
                                       uint8_t(Bytecode::CallPrepared),
                                       1,
                                       uint8_t(-5),
                                       2,
                                       uint8_t(Bytecode::Return)};
        EXPECT_EQ(expected, plain_thunk->code);
        EXPECT_EQ(2u, plain_thunk->constant_table.size());

        auto method =
            interned_string(thread, is_init ? L"__init__" : L"__new__");
        auto captured_name = interned_string(thread, L"captured");
        auto *scope = thread->make_internal_raw<Scope>(thread, nullptr);
        CodeObjectBuilder builder(&context.vm(), nullptr,
                                  module->get_defining_module(), scope, method);
        builder.configure_positional_function(2);
        builder.function_signature().first_default_slot = 1;
        builder.function_signature().default_presence_mask = 1;
        RegisterIndex captured_slot = register_for_scope_slot(
            scope->register_slot_index_for_write(thread, captured_name),
            builder.n_parameters());
        builder.set_n_freevars(1);
        builder.emit_copy_free_vars(0).value();
        {
            CodeObjectBuilder::TemporaryReg fields(builder, is_init ? 2 : 3);
            builder.emit_load_cell_checked(0, captured_slot).value();
            builder.emit_star(0, fields[0]).value();
            builder.emit_mov(0, fields[1], parameter_register(1)).value();
            if(!is_init)
            {
                builder.emit_mov(0, fields[2], parameter_register(0)).value();
            }
            builder.emit_create_tuple(0, fields[0], is_init ? 2 : 3).value();
        }
        if(is_init)
        {
            uint32_t name =
                builder.allocate_constant(captured_name.raw_value()).value();
            builder.emit_store_attr(0, parameter_register(0), name).value();
            builder.emit_lda_none(0).value();
        }
        builder.emit_return(0).value();
        StackHeapRoot<CodeObject> target_code(thread,
                                              builder.finalize().value());
        StackRoot<TValue<Tuple>> closure(thread,
                                         thread->make_object_value<Tuple>(1));
        auto cell = thread->make_object_value<Cell>(Value::from_smi(37));
        closure.extract()->initialize_item_unchecked(thread, 0,
                                                     cell.raw_value());
        StackRoot<TValue<Tuple>> defaults(thread,
                                          thread->make_object_value<Tuple>(1));
        defaults.extract()->initialize_item_unchecked(thread, 0,
                                                      Value::from_smi(73));
        StackRoot<TValue<Function>> target(
            thread, thread->make_object_value<Function>(
                        TValue<CodeObject>::from_oop(target_code.get()),
                        Optional<TValue<String>>::none(),
                        Optional<TValue<Tuple>>::some(defaults.value()),
                        Optional<TValue<Tuple>>::some(closure.value())));
        ASSERT_TRUE(store_attr(context.thread(), cls.raw_value(), method,
                               target.raw_value())
                        .value());

        Value result = thread->call_clovervm_function(invoke.value());
        ASSERT_FALSE(result.is_exception_marker());
        if(is_init)
        {
            ASSERT_EQ(cls.extract(), thread->class_of_value(result));
            result = load_attr(thread, result, captured_name);
        }
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        const Tuple *fields = native_cast<Tuple>(result);
        ASSERT_EQ(is_init ? 2u : 3u, fields->size());
        EXPECT_EQ(Value::from_smi(37), fields->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(73), fields->item_unchecked(1));
        if(!is_init)
        {
            EXPECT_EQ(cls.raw_value(), fields->item_unchecked(2));
        }

        ASSERT_NE(nullptr, cls.extract()->current_constructor_thunk());
        CodeObject *closure_thunk =
            cls.extract()->current_constructor_thunk()->code_object.extract();
        EXPECT_EQ(expected, closure_thunk->code);
        ASSERT_EQ(2u, closure_thunk->constant_table.size());
        EXPECT_EQ(target.raw_value(), closure_thunk->constant_table[1].value());
    }
}

TEST(Interpreter, each_call_replaces_the_suspended_bytecode_pc)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), context.run_file(LR"(
def b(fail):
    if fail: raise ValueError()
    return 1
def c(fail):
    if fail: raise ValueError()
    return 2
def a(first, second):
    try:
        x = b(first)
    except ValueError:
        x = 10
    try:
        y = c(second)
    except ValueError:
        y = 20
    return x + y
assert a(False, False) == 3
assert a(True, False) == 12
assert a(False, True) == 21
assert a(True, True) == 30
True
)"));
}

TEST(Interpreter, argument_reservation_aligns_without_writing_slots)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(uint32_t count: {0u, 1u, 2u, 3u, 4u})
    {
        SCOPED_TRACE(count);
        TValue<String> name =
            context.vm().get_or_create_interned_string_value(L"<reservation>");
        CodeObjectBuilder builder(&context.vm(), nullptr,
                                  context.vm().global_builtins_module(),
                                  context.thread()->make_internal_raw<Scope>(
                                      context.thread(), nullptr),
                                  name);
        builder.configure_positional_function(count);
        builder.emit_return_to_native(0).value();
        CodeObject *callee = builder.finalize().value();

        alignas(16) std::array<Value, 8> storage;
        Value marker = Value::from_smi(91);
        storage.fill(marker);
        Value *caller_low = storage.data() + 6;
        Value *args = callee->reserve_arguments(caller_low);
        ASSERT_EQ(caller_low - count - (count % 2), args);
        EXPECT_EQ(callee->interpreter_frame_pointer(caller_low),
                  args - FrameAboveFpSlots);
        for(Value slot: storage)
        {
            EXPECT_EQ(marker, slot);
        }
    }
}

TEST(Interpreter, enter_initializes_native_frame_before_first_poll)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(uint32_t logical_slots: {0u, 1u, 2u, 3u, 8u, 65534u})
    {
        SCOPED_TRACE(logical_slots);
        TValue<String> name =
            context.vm().get_or_create_interned_string_value(L"<enter-test>");
        CodeObjectBuilder builder(
            &context.vm(), nullptr,
            TValue<ModuleObject>::from_oop(context.make_test_module_object(
                name, context.vm().global_builtins_module().raw_value())),
            nullptr, name);
        if(logical_slots != 0)
        {
            CodeObjectBuilder::TemporaryReg slots(builder, logical_slots);
        }
        builder.n_parameters() = 1;
        builder.n_positional_parameters() = 1;
        builder.function_signature().n_pos_or_kw_parameters = 1;
        builder.emit_return_to_native(0).value();
        CodeObject *code = builder.finalize().value();
        uint32_t padded_slots = (logical_slots + 1) & ~1u;
        EXPECT_EQ(padded_slots,
                  decode_instruction(*code, 0).operands()[0].value);

        bool visited = false;
        context.vm().set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *, Value, Value *fp,
               CodeObject *active, uint32_t offset,
               const PublishedFrameState &) {
                *static_cast<bool *>(opaque) = true;
                EXPECT_EQ(offset, bytecode_length(Bytecode::Enter));
                EXPECT_EQ(fp[parameter_register(0)], Value::from_smi(91));
                EXPECT_EQ(fp[FrameHeaderCodeObjectOffset],
                          Value::from_oop(active));
                EXPECT_TRUE(fp[FrameHeaderSavedPcOffset].is_not_present());
                EXPECT_TRUE(fp[FrameHeaderContinuationOffset].is_not_present());
                EXPECT_TRUE(fp[FrameHeaderSavedOperandOffset].is_not_present());
                for(Value *slot = active->interpreter_frame_low(fp);
                    slot < fp - FrameBelowFpSlots; ++slot)
                    ASSERT_TRUE(slot->is_not_present());
            },
            &visited);
        context.vm().request_collection(CollectionKind::Full);
        EXPECT_EQ(Value::from_smi(0),
                  run_interpreter(Value::from_smi(91), nullptr, 0, code,
                                  context.thread()));
        context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
        EXPECT_TRUE(visited);
    }
}
