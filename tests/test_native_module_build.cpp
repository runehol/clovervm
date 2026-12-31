#include "api/extension_handle.h"
#include "build_config.h"
#include "builtin_types/bigint.h"
#include "builtin_types/dict.h"
#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "bytecode/bytecode.h"
#include "compiler/scope.h"
#include "gc/clover_heap_adapter.h"
#include "gc_test_helpers.h"
#include "import_system/import_system.h"
#include "import_system/module_finder.h"
#include "memory/managed_frame_roots.h"
#include "memory/native_layout_descriptor.h"
#include "memory/native_root_slots.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"
#include "thread_roots.h"
#include <array>
#include <filesystem>
#include <gtest/gtest.h>
#include <limits>
#include <optional>
#include <span>
#include <utility>

using namespace cl;

namespace
{
    Value sys_modules_get(test::VmTestContext &context, TValue<String> name)
    {
        return context.vm()
            .imported_modules()
            .extract()
            ->get_item_for_str(context.thread(), name)
            .value();
    }

    bool sys_modules_contains(test::VmTestContext &context, TValue<String> name)
    {
        return context.vm()
            .imported_modules()
            .extract()
            ->contains_for_str(context.thread(), name)
            .value();
    }

    CodeObject *builtin_dict_code(VirtualMachine &vm, const wchar_t *name)
    {
        return vm.dict_class()
            ->get_own_property(vm.get_or_create_interned_string_value(name))
            .get_ptr<Function>()
            ->code_object.extract();
    }
}  // namespace

TEST(NativeModuleBuild, InitializerFrameSurvivesManagedReentry)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    CodeObject *importer = context.compile_file(LR"(
def run_import():
    held = [19]
    import _test_native
    assert _test_native.initializer_held == 381.75
    assert held == [19]
run_import()
)");
    ASSERT_NE(nullptr, importer);
    CodeObject *layout =
        context.vm().native_module_initializer_layout().value();
    ASSERT_EQ(native_handle_detail::frame_handle_cell_count,
              layout->get_interpreter_below_fp_slots());
    Value import_hook =
        context.vm().global_builtins_module().extract()->get_own_property(
            context.vm().get_or_create_interned_string_value(L"__import__"));
    ASSERT_TRUE(has_native_layout<Function>(import_hook));
    StackRoot<TValue<Float>> replacement(
        thread, thread->make_object_value<Float>(381.75));
    struct Observation
    {
        TValue<String> importer_name;
        TValue<String> held_name;
        CodeObject *import_hook;
        CodeObject *layout;
        CodeObject *dict_set_item;
        CodeObject *dict_contains;
        Borrowed<TValue<Float>> replacement;
        PublishedFrameState importer{};
        Value *import_hook_fp = nullptr;
        int initializer_polls = 0;
    } observation{
        context.vm().get_or_create_interned_string_value(L"run_import"),
        context.vm().get_or_create_interned_string_value(L"held"),
        import_hook.get_ptr<Function>()->code_object.extract(),
        layout,
        builtin_dict_code(context.vm(), L"__setitem__"),
        builtin_dict_code(context.vm(), L"__contains__"),
        replacement.borrow()};

    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *active_thread, Value, Value *fp,
           CodeObject *code, uint32_t pc_offset,
           const PublishedFrameState &record) {
            auto &observed = *static_cast<Observation *>(opaque);
            if(pc_offset != bytecode_length(Bytecode::Enter))
            {
                return;
            }
            if(code->name.value() == observed.importer_name)
            {
                observed.importer = record;
                return;
            }
            if(code == observed.import_hook)
            {
                observed.import_hook_fp = fp;
                return;
            }
            if(code != observed.dict_set_item && code != observed.dict_contains)
            {
                return;
            }
            EXPECT_EQ(observed.initializer_polls == 0 ? observed.dict_set_item
                                                      : observed.dict_contains,
                      code);

            ASSERT_NE(nullptr, observed.importer.frame_pointer);
            ASSERT_NE(nullptr, observed.import_hook_fp);
            Value *initializer_fp = observed.layout->interpreter_frame_pointer(
                observed.import_hook_fp -
                observed.import_hook->get_interpreter_below_fp_slots());
            Value *initializer_low =
                initializer_fp -
                observed.layout->get_interpreter_below_fp_slots();
            auto *adapter_fp = decode_frame_payload_ptr<Value *>(
                fp[FrameHeaderPreviousFpOffset]);
            auto *adapter =
                fp[FrameHeaderReturnCodeObjectOffset].get_ptr<CodeObject>();
            EXPECT_EQ(adapter->interpreter_frame_pointer(initializer_low),
                      adapter_fp);
            EXPECT_EQ(initializer_fp,
                      decode_frame_payload_ptr<Value *>(
                          adapter_fp[FrameHeaderPreviousFpOffset]));
            EXPECT_EQ(Value::from_oop(observed.layout),
                      adapter_fp[FrameHeaderReturnCodeObjectOffset]);
            EXPECT_EQ(fp, record.frame_pointer);
            EXPECT_EQ(Value::from_oop(code),
                      record.active_code_object_or_not_present);
            EXPECT_LT(record.frame_low(), initializer_low);
            EXPECT_EQ(observed.import_hook_fp,
                      decode_frame_payload_ptr<Value *>(
                          initializer_fp[FrameHeaderPreviousFpOffset]));
            EXPECT_EQ(Value::from_oop(observed.import_hook),
                      initializer_fp[FrameHeaderReturnCodeObjectOffset]);
            auto *hook_adapter_fp = decode_frame_payload_ptr<Value *>(
                observed.import_hook_fp[FrameHeaderPreviousFpOffset]);
            EXPECT_EQ(observed.importer.frame_pointer,
                      decode_frame_payload_ptr<Value *>(
                          hook_adapter_fp[FrameHeaderPreviousFpOffset]));
            EXPECT_EQ(observed.importer.active_code_object_or_not_present,
                      hook_adapter_fp[FrameHeaderReturnCodeObjectOffset]);
            auto *importer_code =
                observed.importer.active_code_object_or_not_present
                    .get_ptr<CodeObject>();
            RegisterIndex held_reg =
                importer_code->get_local_scope_ptr()->lookup_slot_index_local(
                    observed.held_name);
            ASSERT_GE(held_reg, 0);
            Value importer_held =
                observed.importer
                    .frame_pointer[importer_code->frame_offset_for_register(
                        uint32_t(held_reg))];
            ASSERT_TRUE(has_native_layout<List>(importer_held));
            Value module =
                initializer_fp[observed.layout->frame_offset_for_register(0)];
            ASSERT_TRUE(has_native_layout<ModuleObject>(module));
            Value held = initializer_low[0];
            ASSERT_TRUE(has_native_layout<Float>(held));
            if(observed.initializer_polls == 0)
            {
                EXPECT_EQ(137.25, held.get_ptr<Float>()->value());
            }
            else
            {
                EXPECT_EQ(observed.replacement.raw_value(), held);
            }
            for(Value *slot = initializer_low + 3; slot != initializer_fp;
                ++slot)
            {
                EXPECT_TRUE(slot->is_not_present());
            }
            auto roots = cl::test::collect_thread_roots(*active_thread);
            EXPECT_TRUE(roots.contains(held.get_ptr<Float>()));
            EXPECT_TRUE(roots.contains(module.get_ptr<ModuleObject>()));
            EXPECT_TRUE(roots.contains(importer_held.get_ptr<List>()));

            bool saw_module = false;
            bool saw_importer_held = false;
            unsigned handle_visits = 0;
            visit_managed_frame_root_slots(
                *active_thread, record, [&](HeapReferenceSlot slot) {
                    HeapObject *object = slot.load_pointer();
                    saw_module |= object == module.as.ptr;
                    saw_importer_held |= object == importer_held.as.ptr;
                    if(object == held.as.ptr)
                    {
                        ++handle_visits;
                        if(observed.initializer_polls == 0)
                        {
                            slot.rewrite_pointer(
                                observed.replacement.extract());
                        }
                    }
                });
            EXPECT_TRUE(saw_module);
            EXPECT_TRUE(saw_importer_held);
            EXPECT_EQ(1u, handle_visits);
            EXPECT_EQ(observed.replacement.raw_value(), initializer_low[0]);
            ++observed.initializer_polls;
        },
        &observation);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = thread->run_clovervm_code_object(importer);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_FALSE(result.is_exception_marker());
    EXPECT_EQ(2, observation.initializer_polls);
    EXPECT_EQ(thread->clover_frame_sentinel(), thread->clover_frame_frontier());
}

TEST(NativeModuleBuild, InitializerRegistersExportsAfterModuleRewrite)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto name =
        context.vm().get_or_create_interned_string_value(L"_test_native");
    StackRoot<TValue<ModuleObject>> replacement(
        thread, TValue<ModuleObject>::from_oop(context.make_test_module_object(
                    name, context.vm().global_builtins_module().raw_value())));
    struct Observation
    {
        test::VmTestContext &context;
        TValue<String> name;
        Borrowed<TValue<ModuleObject>> replacement;
        CodeObject *dict_set_item;
        bool rewrote = false;
    } observation{context, name, replacement.borrow(),
                  builtin_dict_code(context.vm(), L"__setitem__")};
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *code,
           uint32_t offset, const PublishedFrameState &record) {
            auto &observed = *static_cast<Observation *>(opaque);
            if(observed.rewrote || code != observed.dict_set_item ||
               offset != bytecode_length(Bytecode::Enter))
            {
                return;
            }
            Value original = sys_modules_get(observed.context, observed.name);
            ASSERT_TRUE(has_native_layout<ModuleObject>(original));
            size_t frame_cells = 0;
            visit_managed_frame_root_slots(
                *thread, record, [&](HeapReferenceSlot slot) {
                    if(slot.load_pointer() == original.as.ptr)
                    {
                        slot.rewrite_pointer(observed.replacement.extract());
                        ++frame_cells;
                    }
                });
            EXPECT_EQ(1u, frame_cells);
            size_t owning_cells = 0;
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                if(slot.load_pointer() == original.as.ptr)
                {
                    slot.rewrite_pointer(observed.replacement.extract());
                    ++owning_cells;
                }
            });
            // The importer's Root publishes a writable native cell.
            EXPECT_EQ(1u, owning_cells);
            observed.rewrote = true;
        },
        &observation);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = import_module_absolute(thread, name);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);

    ASSERT_TRUE(observation.rewrote);
    ASSERT_TRUE(has_native_layout<ModuleObject>(result));
    StackRoot<TValue<ModuleObject>> imported(
        thread, TValue<ModuleObject>::from_value_assumed(result));
    Value cached = sys_modules_get(context, name);
    EXPECT_EQ(cached, imported.raw_value());
    EXPECT_NE(replacement.raw_value(), imported.raw_value());
    auto answer = context.vm().get_or_create_interned_string_value(L"answer");
    EXPECT_TRUE(imported.extract()->get_own_property(answer).is_not_present());
    EXPECT_EQ(Value::from_smi(42),
              replacement.extract()->get_own_property(answer));
    auto answer_func =
        context.vm().get_or_create_interned_string_value(L"answer_func");
    EXPECT_TRUE(has_native_layout<Function>(
        replacement.extract()->get_own_property(answer_func)));
}

TEST(NativeModuleBuild, SafepointTraceReadsSuspendedRootsBeforeReclamation)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    CodeObject *importer = context.compile_file(LR"(
def make_held(offset):
    return [19.0 + offset]

def run_import():
    held = make_held(0.25)
    import _test_native
    assert _test_native.initializer_held == 137.25
    assert held == [19.25]
run_import()
)");
    ASSERT_NE(nullptr, importer);
    auto *first = thread->make_object_raw<List>();
    auto *second = thread->make_object_raw<List>();
    first->append(thread, Value::from_oop(second));
    second->append(thread, Value::from_oop(first));

    struct Observation
    {
        ThreadState *thread;
        TValue<String> importer_name;
        TValue<String> held_name;
        CodeObject *initializer_layout;
        CodeObject *dict_set_item;
        CodeObject *dict_contains;
        List *first;
        List *second;
        Value *importer_slot = nullptr;
        Value *handle_slot = nullptr;
        Value importer_value = Value::not_present();
        Value handle_value = Value::not_present();
        Value child = Value::not_present();
        unsigned observations = 0;
    } observed{thread,
               vm.get_or_create_interned_string_value(L"run_import"),
               vm.get_or_create_interned_string_value(L"held"),
               vm.native_module_initializer_layout().value(),
               builtin_dict_code(vm, L"__setitem__"),
               builtin_dict_code(vm, L"__contains__"),
               first,
               second};

    vm.set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *, Value, Value *fp, CodeObject *code,
           uint32_t pc_offset, const PublishedFrameState &) {
            auto &obs = *static_cast<Observation *>(opaque);
            obs.handle_slot = nullptr;
            if((code != obs.dict_set_item && code != obs.dict_contains) ||
               pc_offset != bytecode_length(Bytecode::Enter))
                return;
            EXPECT_EQ(obs.observations == 0 ? obs.dict_set_item
                                            : obs.dict_contains,
                      code);

            // Find the suspended frames directly from the committed links.
            Value *frame = fp;
            CodeObject *frame_code = code;
            Value *handle_slot = nullptr;
            Value *importer_slot = nullptr;
            while(frame != obs.thread->clover_frame_sentinel())
            {
                if(frame_code == obs.initializer_layout)
                    handle_slot = frame_code->interpreter_frame_low(frame);
                if(frame_code->name.value() == obs.importer_name)
                {
                    RegisterIndex reg =
                        frame_code->get_local_scope_ptr()
                            ->lookup_slot_index_local(obs.held_name);
                    ASSERT_GE(reg, 0);
                    importer_slot =
                        frame + frame_code->frame_offset_for_register(reg);
                    break;
                }
                Value caller_code = frame[FrameHeaderReturnCodeObjectOffset];
                frame = decode_frame_payload_ptr<Value *>(
                    frame[FrameHeaderPreviousFpOffset]);
                if(frame != obs.thread->clover_frame_sentinel())
                    frame_code = caller_code.get_ptr<CodeObject>();
            }
            ASSERT_NE(nullptr, handle_slot);
            ASSERT_NE(nullptr, importer_slot);
            ASSERT_TRUE(has_native_layout<Float>(*handle_slot));
            ASSERT_TRUE(has_native_layout<List>(*importer_slot));

            auto *list = importer_slot->get_ptr<List>();
            ASSERT_EQ(1u, list->size());
            obs.child = list->item_unchecked(0);
            ASSERT_TRUE(has_native_layout<Float>(obs.child));
            obs.importer_slot = importer_slot;
            obs.importer_value = *importer_slot;
            obs.handle_value = *handle_slot;
            obs.handle_slot = handle_slot;
        },
        &observed);
    vm.set_safepoint_trace_observer_for_testing(
        [](void *opaque, const gc::CloverHeapAdapter &marks) {
            auto &obs = *static_cast<Observation *>(opaque);
            if(obs.first != nullptr)
            {
                EXPECT_EQ(nullptr, test::trace_survivor(marks, obs.first));
                EXPECT_EQ(nullptr, test::trace_survivor(marks, obs.second));
                obs.first = obs.second = nullptr;
            }
            if(obs.handle_slot == nullptr)
                return;
            ++obs.observations;
            HeapObject *handle =
                test::trace_survivor(marks, obs.handle_value.as.ptr);
            HeapObject *child = test::trace_survivor(marks, obs.child.as.ptr);
            ASSERT_NE(nullptr, handle);
            ASSERT_NE(nullptr, child);
            HeapObject *importer =
                test::trace_survivor(marks, obs.importer_value.as.ptr);
            ASSERT_NE(nullptr, importer);
            EXPECT_EQ(handle, obs.handle_slot->as.ptr);
            ASSERT_EQ(importer, obs.importer_slot->as.ptr);
            EXPECT_EQ(
                child,
                obs.importer_slot->get_ptr<List>()->item_unchecked(0).as.ptr);
        },
        &observed);

    vm.start_forcing_safepoints(cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(
        thread->run_clovervm_code_object(importer).is_exception_marker());
    vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
    vm.set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(2u, observed.observations);
}

TEST(NativeModuleBuild, TestModuleBuildsIntoBuildStdlib)
{
    std::filesystem::path module_path =
        std::filesystem::path(CL_BUILD_STDLIB_DIR) /
        (std::wstring(L"_test_native") + CL_NATIVE_MODULE_SUFFIX);

    EXPECT_TRUE(std::filesystem::is_regular_file(module_path))
        << module_path.string();
}

TEST(NativeModuleBuild, FinderDiscoversTestModuleAsNativeExtension)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    std::optional<ModuleSpec> spec =
        find_module_spec(context.thread(), L"_test_native", L"_test_native",
                         sys_path(context.thread()));
    ASSERT_TRUE(spec.has_value());
    EXPECT_EQ(ModuleSpecKind::NativeExtension, spec->kind);
    EXPECT_EQ(L"_test_native", spec->name);
    EXPECT_FALSE(spec->is_package);
    EXPECT_EQ((std::filesystem::path(CL_BUILD_STDLIB_DIR) /
               (std::wstring(L"_test_native") + CL_NATIVE_MODULE_SUFFIX))
                  .lexically_normal()
                  .wstring(),
              spec->origin);
    EXPECT_TRUE(spec->submodule_search_locations.empty());
}

TEST(NativeModuleBuild, ImportingNativeExtensionPopulatesModuleGlobals)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> name =
        context.vm().get_or_create_interned_string_value(L"_test_native");
    Value *frontier = context.thread()->clover_frame_frontier();
    PublishedFrameState publication = context.thread()->published_frame();
    Value imported = import_module_absolute(context.thread(), name);
    ASSERT_FALSE(imported.is_exception_marker());
    EXPECT_EQ(frontier, context.thread()->clover_frame_frontier());
    EXPECT_EQ(publication.frame_pointer,
              context.thread()->published_frame().frame_pointer);
    ASSERT_TRUE(has_native_layout<ModuleObject>(imported));
    StackRoot<TValue<ModuleObject>> module(
        context.thread(), TValue<ModuleObject>::from_value_assumed(imported));

    TValue<String> answer_name =
        context.vm().get_or_create_interned_string_value(L"answer");
    EXPECT_EQ(Value::from_smi(42),
              module.extract()->get_own_property(answer_name));
    TValue<String> greeting_name =
        context.vm().get_or_create_interned_string_value(L"greeting");
    Value greeting = module.extract()->get_own_property(greeting_name);
    ASSERT_TRUE(has_native_layout<String>(greeting));
    EXPECT_EQ(std::wstring(L"hello \u03bb"),
              std::wstring(
                  string_view(TValue<String>::from_value_assumed(greeting))));
    TValue<String> nothing_name =
        context.vm().get_or_create_interned_string_value(L"nothing");
    EXPECT_EQ(Value::None(), module.extract()->get_own_property(nothing_name));
    TValue<String> overflow_init_name =
        context.vm().get_or_create_interned_string_value(
            L"overflow_init_value");
    Value overflow_init =
        module.extract()->get_own_property(overflow_init_name);
    ASSERT_TRUE(has_native_layout<Float>(overflow_init));
    EXPECT_DOUBLE_EQ(4.5, overflow_init.get_ptr<Float>()->value());
    TValue<String> answer_func_name =
        context.vm().get_or_create_interned_string_value(L"answer_func");
    Value answer_func = module.extract()->get_own_property(answer_func_name);
    ASSERT_TRUE(has_native_layout<Function>(answer_func));
    CodeObject *answer_code =
        answer_func.get_ptr<Function>()->code_object.extract();
    EXPECT_EQ(native_handle_detail::frame_handle_cell_count,
              answer_code->get_padded_n_ordinary_below_frame_slots());
    Optional<TValue<String>> answer_func_docstring =
        native_cast<Function>(answer_func)->docstring.value();
    ASSERT_TRUE(answer_func_docstring.has_value());
    EXPECT_EQ(L"Return 42.",
              std::wstring(string_as_wchar_t(answer_func_docstring.value())));
    EXPECT_EQ(Value::from_smi(42),
              context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(answer_func)));

    TValue<String> identity_func_name =
        context.vm().get_or_create_interned_string_value(L"identity_func");
    Value identity_func =
        module.extract()->get_own_property(identity_func_name);
    ASSERT_TRUE(has_native_layout<Function>(identity_func));
    EXPECT_EQ(Value::from_smi(123),
              context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(identity_func),
                  Value::from_smi(123)));

    TValue<String> is_identical_name =
        context.vm().get_or_create_interned_string_value(L"is_identical");
    Value is_identical = module.extract()->get_own_property(is_identical_name);
    ASSERT_TRUE(has_native_layout<Function>(is_identical));
    StackRoot<TValue<Function>> is_identical_function(
        context.thread(), TValue<Function>::from_value_assumed(is_identical));
    Value same_string =
        context.vm().get_or_create_interned_string_value(L"same").raw_value();
    EXPECT_EQ(Value::from_smi(1),
              context.thread()->call_clovervm_function(
                  is_identical_function.value(), same_string, same_string));
    Value first_string =
        context.thread()->make_object_value<String>(L"same").raw_value();
    Value second_string =
        context.thread()->make_object_value<String>(L"same").raw_value();
    EXPECT_EQ(Value::from_smi(0),
              context.thread()->call_clovervm_function(
                  is_identical_function.value(), first_string, second_string));

    Value left_nan =
        context.thread()
            ->make_object_value<Float>(std::numeric_limits<double>::quiet_NaN())
            .raw_value();
    Value right_nan =
        context.thread()
            ->make_object_value<Float>(std::numeric_limits<double>::quiet_NaN())
            .raw_value();
    ASSERT_NE(left_nan, right_nan);
    EXPECT_EQ(Value::from_smi(1),
              context.thread()->call_clovervm_function(
                  is_identical_function.value(), left_nan, right_nan));

    TValue<String> double_constant_name =
        context.vm().get_or_create_interned_string_value(L"double_constant");
    Value double_constant =
        module.extract()->get_own_property(double_constant_name);
    ASSERT_TRUE(has_native_layout<Function>(double_constant));
    Value double_constant_result = context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(double_constant));
    ASSERT_TRUE(has_native_layout<Float>(double_constant_result));
    EXPECT_DOUBLE_EQ(1.5, double_constant_result.get_ptr<Float>()->value());

    TValue<String> float_plus_one_name =
        context.vm().get_or_create_interned_string_value(L"float_plus_one");
    Value float_plus_one =
        module.extract()->get_own_property(float_plus_one_name);
    ASSERT_TRUE(has_native_layout<Function>(float_plus_one));
    StackRoot<TValue<Function>> plus_one(
        context.thread(), TValue<Function>::from_value_assumed(float_plus_one));
    Value smi_float_result = context.thread()->call_clovervm_function(
        plus_one.value(), Value::from_smi(2));
    ASSERT_TRUE(has_native_layout<Float>(smi_float_result));
    EXPECT_DOUBLE_EQ(3.0, smi_float_result.get_ptr<Float>()->value());
    Value float_float_result = context.thread()->call_clovervm_function(
        plus_one.value(),
        context.thread()->make_object_value<Float>(2.5).raw_value());
    ASSERT_TRUE(has_native_layout<Float>(float_float_result));
    EXPECT_DOUBLE_EQ(3.5, float_float_result.get_ptr<Float>()->value());
    Value non_float_result = context.thread()->call_clovervm_function(
        plus_one.value(), Value::None());
    EXPECT_TRUE(non_float_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"value cannot be converted to float",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(exception))));
    context.thread()->clear_pending_exception();

    TValue<String> tuple2_name =
        context.vm().get_or_create_interned_string_value(L"tuple2");
    Value tuple2 = module.extract()->get_own_property(tuple2_name);
    ASSERT_TRUE(has_native_layout<Function>(tuple2));
    Value tuple2_result = context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(tuple2), Value::from_smi(5),
        Value::from_smi(8));
    ASSERT_TRUE(has_native_layout<Tuple>(tuple2_result));
    Tuple *tuple2_object = tuple2_result.get_ptr<Tuple>();
    ASSERT_EQ(2u, tuple2_object->size());
    EXPECT_EQ(Value::from_smi(5), tuple2_object->item_unchecked(0));
    EXPECT_EQ(Value::from_smi(8), tuple2_object->item_unchecked(1));

    TValue<String> tuple3_name =
        context.vm().get_or_create_interned_string_value(L"tuple3");
    Value tuple3 = module.extract()->get_own_property(tuple3_name);
    ASSERT_TRUE(has_native_layout<Function>(tuple3));
    Value tuple3_result = context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(tuple3), Value::from_smi(1),
        Value::from_smi(2), Value::from_smi(3));
    ASSERT_TRUE(has_native_layout<Tuple>(tuple3_result));
    Tuple *tuple3_object = tuple3_result.get_ptr<Tuple>();
    ASSERT_EQ(3u, tuple3_object->size());
    EXPECT_EQ(Value::from_smi(1), tuple3_object->item_unchecked(0));
    EXPECT_EQ(Value::from_smi(2), tuple3_object->item_unchecked(1));
    EXPECT_EQ(Value::from_smi(3), tuple3_object->item_unchecked(2));

    TValue<String> empty_tuple_name =
        context.vm().get_or_create_interned_string_value(L"empty_tuple");
    Value empty_tuple = module.extract()->get_own_property(empty_tuple_name);
    ASSERT_TRUE(has_native_layout<Function>(empty_tuple));
    Value empty_tuple_result = context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(empty_tuple));
    ASSERT_TRUE(has_native_layout<Tuple>(empty_tuple_result));
    EXPECT_TRUE(empty_tuple_result.get_ptr<Tuple>()->empty());

    TValue<String> bad_tuple_name =
        context.vm().get_or_create_interned_string_value(L"bad_tuple");
    Value bad_tuple = module.extract()->get_own_property(bad_tuple_name);
    ASSERT_TRUE(has_native_layout<Function>(bad_tuple));
    Value bad_tuple_result = context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(bad_tuple));
    EXPECT_TRUE(bad_tuple_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> bad_tuple_exception =
        context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"ValueError"),
              bad_tuple_exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"native extension tuple items must not be null",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(bad_tuple_exception))));
    context.thread()->clear_pending_exception();

    auto expect_sum_result = [&](const wchar_t *function_name, double expected,
                                 auto... args) {
        TValue<String> sum_name =
            context.vm().get_or_create_interned_string_value(function_name);
        Value sum = module.extract()->get_own_property(sum_name);
        ASSERT_TRUE(has_native_layout<Function>(sum));
        Value sum_result = context.thread()->call_clovervm_function(
            TValue<Function>::from_value_assumed(sum), args...);
        ASSERT_TRUE(has_native_layout<Float>(sum_result));
        EXPECT_DOUBLE_EQ(expected, sum_result.get_ptr<Float>()->value());
    };
    expect_sum_result(L"sum2", 3.0, Value::from_smi(1), Value::from_smi(2));
    expect_sum_result(L"sum3", 6.0, Value::from_smi(1), Value::from_smi(2),
                      Value::from_smi(3));
    expect_sum_result(L"sum4", 10.0, Value::from_smi(1), Value::from_smi(2),
                      Value::from_smi(3), Value::from_smi(4));
    expect_sum_result(L"sum5", 15.0, Value::from_smi(1), Value::from_smi(2),
                      Value::from_smi(3), Value::from_smi(4),
                      Value::from_smi(5));
    expect_sum_result(L"sum6", 21.0, Value::from_smi(1), Value::from_smi(2),
                      Value::from_smi(3), Value::from_smi(4),
                      Value::from_smi(5), Value::from_smi(6));
    expect_sum_result(L"sum7", 28.0, Value::from_smi(1), Value::from_smi(2),
                      Value::from_smi(3), Value::from_smi(4),
                      Value::from_smi(5), Value::from_smi(6),
                      Value::from_smi(7));

    Value cached = sys_modules_get(context, name);
    EXPECT_EQ(module.raw_value(), cached);
}

TEST(NativeModuleBuild, NativeDoubleConversionAcceptsBoolAndBigInt)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(),
              context.run_file(L"from _test_native import sum2\n"
                               L"assert sum2(True, False) == 1.0\n"
                               L"assert sum2(2**100 + 1, -(2**100)) == 0.0\n"
                               L"try:\n"
                               L"    sum2(10**1000, '2')\n"
                               L"except OverflowError:\n"
                               L"    pass\n"
                               L"else:\n"
                               L"    assert False\n"
                               L"True\n"));
}

TEST(NativeModuleBuild, BooleanFactoriesReturnExactSingletons)
{
    test::VmTestContext context;

    EXPECT_EQ(Value::True(),
              context.run_file(
                  L"from _test_native import true_value, false_value, "
                  L"true_func, false_func, boolean_pair\n"
                  L"assert true_value is True\n"
                  L"assert false_value is False\n"
                  L"assert true_value.__class__ is bool\n"
                  L"assert false_value.__class__ is bool\n"
                  L"for i in range(3):\n"
                  L"    pair = boolean_pair()\n"
                  L"    t = pair[0]\n"
                  L"    f = pair[1]\n"
                  L"    assert t is True and f is False\n"
                  L"    assert t.__class__ is bool and f.__class__ is bool\n"
                  L"    assert true_func() is t\n"
                  L"    assert false_func() is f\n"
                  L"    assert t is true_value and f is false_value\n"
                  L"True\n"));
}

namespace
{
    clover_handle exercise_handle_borrows(clover_context *ctx,
                                          clover_handle argument,
                                          clover_handle callback,
                                          clover_handle replacement)
    {
        ThreadState *thread = ctx->thread;
        auto *vm = thread->get_machine();
        auto native_root_count = [&] {
            size_t count = 0;
            thread->visit_native_root_slots(
                [&](HeapReferenceSlot) { ++count; });
            return count;
        };
        const size_t roots = native_root_count();
        Borrowed<> input = borrow_handle(argument);
        auto fixed = allocate_handle(
            ctx, thread->make_object_value<Float>(2.0).raw_value());
        Borrowed<> local = borrow_handle(fixed);
        // The last frame cell links the first overflow chunk.
        constexpr size_t capacity =
            native_handle_detail::frame_handle_cell_count - 1;
        for(size_t i = 1; i < capacity; ++i)
            allocate_handle(ctx, Value::None());
        auto overflow = allocate_handle(
            ctx, thread->make_object_value<Float>(3.0).raw_value());
        Borrowed<> extra = borrow_handle(overflow);
        EXPECT_EQ(roots, native_root_count());

        struct Rewrite
        {
            Value argument, fixed, overflow, replacement;
        } rewrite{resolve_handle(argument), resolve_handle(fixed),
                  resolve_handle(overflow), resolve_handle(replacement)};
        EXPECT_EQ(rewrite.argument, input.value());
        EXPECT_EQ(rewrite.fixed, local.value());
        EXPECT_EQ(rewrite.overflow, extra.value());
        vm->set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *,
               uint32_t, const PublishedFrameState &record) {
                auto &state = *static_cast<Rewrite *>(opaque);
                HeapObject *chunk = nullptr;
                // The caller can also retain copies of the argument.
                visit_managed_frame_root_slots(
                    *thread, record, [&](HeapReferenceSlot slot) {
                        HeapObject *object = slot.load_pointer();
                        if(object == state.argument.as.ptr ||
                           object == state.fixed.as.ptr)
                            slot.rewrite_pointer(state.replacement.as.ptr);
                        else if(object && object->native_layout_id() ==
                                              NativeLayoutId::HandleChunk)
                            chunk = object;
                    });
                ASSERT_NE(nullptr, chunk);
                visit_strong_reference_slots(
                    chunk, [&](HeapReferenceSlot slot) {
                        if(slot.load_pointer() == state.overflow.as.ptr)
                            slot.rewrite_pointer(state.replacement.as.ptr);
                    });
            },
            &rewrite);
        vm->request_collection(CollectionKind::Full);
        Value result =
            thread->call_value_positional(resolve_handle(callback), nullptr, 0);
        vm->set_safepoint_callback_for_testing(nullptr, nullptr);
        if(result.is_exception_marker())
            return allocate_handle(ctx, result);

        EXPECT_EQ(roots, native_root_count());
        Value expected = resolve_handle(replacement);
        EXPECT_EQ(expected, input.value());
        EXPECT_EQ(expected, local.value());
        EXPECT_EQ(expected, extra.value());
        EXPECT_EQ(resolve_handle(argument), input.value());
        EXPECT_EQ(resolve_handle(fixed), local.value());
        EXPECT_EQ(resolve_handle(overflow), extra.value());
        return overflow;
    }
}  // namespace

TEST(NativeModuleBuild, BorrowedHandlesFollowSlotRewritesAcrossReentry)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<> callback(thread, context.run_file(L"def poll(): pass\npoll\n"));
    ASSERT_TRUE(has_native_layout<Function>(callback.value()));
    auto extension = make_extension_function(
        &context.vm(), interned_string(thread, L"borrow_handles"),
        exercise_handle_borrows, Optional<TValue<String>>::none());
    ASSERT_FALSE(extension.has_exception());
    StackRoot<TValue<Float>> original(thread,
                                      thread->make_object_value<Float>(1.0));
    StackRoot<TValue<Float>> replacement(thread,
                                         thread->make_object_value<Float>(4.0));
    Value result = thread->call_clovervm_function(
        extension.value(), original.raw_value(), callback.value(),
        replacement.raw_value());
    EXPECT_EQ(replacement.raw_value(), result);
}

TEST(NativeModuleBuild, ExtensionCallCanOverflowIndirectHandleStorage)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    EXPECT_EQ(Value::None(),
              context.run_file(L"from _test_native import overflow_handles\n"
                               L"assert overflow_handles() == 69.5\n"
                               L"None\n"));
}

TEST(NativeModuleBuild, TimeWrapperImportsNativeExtensionFunctions)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value result = context.run_file(L"import time\n"
                                    L"before = time.monotonic()\n"
                                    L"wall = time.time()\n"
                                    L"time.sleep(0)\n"
                                    L"after = time.monotonic()\n"
                                    L"result = after >= before and wall > 0.0\n"
                                    L"result\n");
    EXPECT_EQ(Value::True(), result);
}

TEST(NativeModuleBuild, TimeSleepRejectsNegativeValues)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value result = context.run_file(L"import time\n"
                                    L"time.sleep(-14)\n");
    EXPECT_TRUE(result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"ValueError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"sleep length must be non-negative",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(exception))));
}

TEST(NativeModuleBuild, TimeFormatsEpochTuples)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value asctime_result =
        context.run_file(L"import time\n"
                         L"epoch = time.gmtime(0)\n"
                         L"result = len(time.asctime(epoch))\n"
                         L"result\n");
    EXPECT_EQ(Value::from_smi(24), asctime_result);

    Value strftime_result = context.run_file(
        L"import time\n"
        L"epoch = time.gmtime(0)\n"
        L"result = len(time.strftime(\"%Y-%m-%d %H:%M:%S\", epoch))\n"
        L"result\n");
    EXPECT_EQ(Value::from_smi(19), strftime_result);
}

TEST(NativeModuleBuild, NativeMathModuleExportsSqrt)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value result = context.run_file(L"import _math\n"
                                    L"result = _math.sqrt(3) > 1.7 and "
                                    L"_math.sqrt(3) < 1.8 and "
                                    L"_math.sqrt(4.0) == 2.0\n"
                                    L"result\n");
    EXPECT_EQ(Value::True(), result);
}

TEST(NativeModuleBuild, NativeMathSqrtReportsErrors)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value negative_result = context.run_file(L"import _math\n"
                                             L"_math.sqrt(-1.0)\n");
    EXPECT_TRUE(negative_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> negative_exception =
        context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"ValueError"),
              negative_exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"math domain error",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(negative_exception))));
    context.thread()->clear_pending_exception();

    Value type_result = context.run_file(L"import _math\n"
                                         L"_math.sqrt(None)\n");
    EXPECT_TRUE(type_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> type_exception =
        context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              type_exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"value cannot be converted to float",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(type_exception))));
}

TEST(NativeModuleBuild, StdlibMathWrapperUsesTrustedSqrt)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value result = context.run_file(L"import math\n"
                                    L"result = math.sqrt(3) > 1.7 and "
                                    L"math.sqrt(3) < 1.8 and "
                                    L"math.sqrt(4.0) == 2.0\n"
                                    L"result\n");
    EXPECT_EQ(Value::True(), result);
}

TEST(NativeModuleBuild, StdlibMathSqrtReportsTrustedErrors)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value negative_result = context.run_file(L"import math\n"
                                             L"math.sqrt(-1.0)\n");
    EXPECT_TRUE(negative_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> negative_exception =
        context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"ValueError"),
              negative_exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"math domain error",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(negative_exception))));
    context.thread()->clear_pending_exception();

    Value type_result = context.run_file(L"import math\n"
                                         L"math.sqrt(None)\n");
    EXPECT_TRUE(type_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> type_exception =
        context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              type_exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"value cannot be converted to float",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(type_exception))));
}

TEST(NativeModuleBuild, DictionaryCApiCoreOperations)
{
    test::VmTestContext context;

    EXPECT_EQ(Value::True(),
              context.run_file(
                  L"from _test_native import dict_new, dict_check, dict_size, "
                  L"dict_set_item, dict_get_item, dict_contains, "
                  L"dict_set_default, dict_pop, dict_del_item, dict_copy, "
                  L"dict_clear\n"
                  L"d = dict_new()\n"
                  L"dict_kind = dict_check(d)\n"
                  L"non_dict_kind = dict_check(1)\n"
                  L"dict_set_item(d, 1, None)\n"
                  L"present_none = dict_get_item(d, True)\n"
                  L"missing = dict_get_item(d, 2)\n"
                  L"default_hit = dict_set_default(d, True, 8)\n"
                  L"default_insert = dict_set_default(d, 2, 8)\n"
                  L"copy = dict_copy(d)\n"
                  L"popped = dict_pop(d, 1)\n"
                  L"pop_miss = dict_pop(d, 1)\n"
                  L"dict_del_item(d, 2)\n"
                  L"before_clear = dict_size(copy)\n"
                  L"dict_clear(copy)\n"
                  L"dict_kind[0] == 1 and dict_kind[1] == 1 and "
                  L"non_dict_kind[0] == 0 and non_dict_kind[1] == 0 and "
                  L"present_none[0] == 1 and present_none[1] is None and "
                  L"missing[0] == 0 and missing[1] is None and "
                  L"dict_contains(d, True) == 0 and "
                  L"default_hit[0] == 1 and default_hit[1] is None and "
                  L"default_insert[0] == 0 and default_insert[1] == 8 and "
                  L"popped[0] == 1 and popped[1] is None and "
                  L"pop_miss[0] == 0 and pop_miss[1] is None and "
                  L"dict_size(d) == 0 and before_clear == 2 and "
                  L"dict_size(copy) == 0\n"));
}

TEST(NativeModuleBuild, DictionaryCApiStringSnapshotsAndIteration)
{
    test::VmTestContext context;

    EXPECT_EQ(
        Value::True(),
        context.run_file(
            L"from _test_native import dict_new, dict_set_item_string, "
            L"dict_get_item_string, dict_contains_string, "
            L"dict_del_item_string, dict_pop_string, dict_keys, dict_values, "
            L"dict_items, dict_next\n"
            L"d = dict_new()\n"
            L"dict_set_item_string(d, 9)\n"
            L"got = dict_get_item_string(d)\n"
            L"keys = dict_keys(d)\n"
            L"values = dict_values(d)\n"
            L"items = dict_items(d)\n"
            L"first = dict_next(d, 0)\n"
            L"end = dict_next(d, first[1])\n"
            L"contained = dict_contains_string(d)\n"
            L"popped = dict_pop_string(d)\n"
            L"dict_set_item_string(d, 10)\n"
            L"dict_del_item_string(d)\n"
            L"after_delete = dict_contains_string(d)\n"
            L"missing = dict_pop_string(d)\n"
            L"got[0] == 1 and got[1] == 9 and "
            L"contained == 1 and after_delete == 0 and "
            L"len(keys) == 1 and keys[0] == 'key' and "
            L"len(values) == 1 and values[0] == 9 and "
            L"len(items) == 1 and items[0][0] == 'key' and "
            L"items[0][1] == 9 and first[0] == 1 and "
            L"first[2] == 'key' and first[3] == 9 and "
            L"end[0] == 0 and end[2] is None and end[3] is None and "
            L"popped[0] == 1 and popped[1] == 9 and "
            L"missing[0] == 0 and missing[1] is None\n"));
}

TEST(NativeModuleBuild, DictionaryCApiPropagatesHashAndEqualityFailures)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value hash_result =
        context.run_file(L"from _test_native import dict_new, dict_get_item\n"
                         L"class BadHash:\n"
                         L"    def __hash__(self):\n"
                         L"        return 'bad'\n"
                         L"dict_get_item(dict_new(), BadHash())\n");
    EXPECT_TRUE(hash_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              context.thread()
                  ->pending_exception_object()
                  .extract()
                  ->get_shape()
                  ->get_class());
    context.thread()->clear_pending_exception();

    Value equality_result = context.run_file(
        L"from _test_native import dict_new, dict_set_item, dict_get_item\n"
        L"class Stored:\n"
        L"    def __hash__(self):\n"
        L"        return 7\n"
        L"    def __eq__(self, other):\n"
        L"        raise ValueError\n"
        L"class Probe:\n"
        L"    def __hash__(self):\n"
        L"        return 7\n"
        L"d = dict_new()\n"
        L"dict_set_item(d, Stored(), 1)\n"
        L"dict_get_item(d, Probe())\n");
    EXPECT_TRUE(equality_result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"ValueError"),
              context.thread()
                  ->pending_exception_object()
                  .extract()
                  ->get_shape()
                  ->get_class());
    context.thread()->clear_pending_exception();

    Value wrong_receiver =
        context.run_file(L"from _test_native import dict_size\n"
                         L"dict_size(1)\n");
    EXPECT_TRUE(wrong_receiver.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              context.thread()
                  ->pending_exception_object()
                  .extract()
                  ->get_shape()
                  ->get_class());
    context.thread()->clear_pending_exception();

    Value missing_delete =
        context.run_file(L"from _test_native import dict_new, dict_del_item\n"
                         L"dict_del_item(dict_new(), 'missing')\n");
    EXPECT_TRUE(missing_delete.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"KeyError"),
              context.thread()
                  ->pending_exception_object()
                  .extract()
                  ->get_shape()
                  ->get_class());
}

TEST(NativeModuleBuild, DictionaryCApiReloadsManagedOperandsAfterRewrite)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<TValue<CodeObject>> program(
        thread, TValue<CodeObject>::from_oop(context.compile_file(LR"(
from _test_native import dict_set_item, dict_contains

class Key:
    def rewrite_hash(self):
        return 19
    __hash__ = rewrite_hash
    def rewrite_equal(self, other):
        return True
    __eq__ = rewrite_equal

original = {99: None}
replacement = {99: None}
key = Key()
replacement_key = Key()
value = [1]
replacement_value = [2]

def set_entry():
    return dict_set_item(original, key, value)
def contains_entry():
    return dict_contains(replacement, key)
)")));
    ASSERT_FALSE(thread->run_clovervm_code_object(program.extract())
                     .is_exception_marker());
    auto intern = [&](const wchar_t *name) {
        return context.vm().get_or_create_interned_string_value(name);
    };
    auto global = [&](const wchar_t *name) {
        return program.extract()
            ->get_defining_module()
            .extract()
            ->get_own_property(intern(name));
    };
    StackRoot<TValue<Dict>> original(
        thread, TValue<Dict>::from_value_assumed(global(L"original")));
    StackRoot<TValue<Dict>> replacement(
        thread, TValue<Dict>::from_value_assumed(global(L"replacement")));
    StackRoot<> key(thread, global(L"key"));
    StackRoot<> replacement_key(thread, global(L"replacement_key"));
    StackRoot<> value(thread, global(L"value"));
    StackRoot<> replacement_value(thread, global(L"replacement_value"));
    using Rewrite = std::pair<Borrowed<>, Borrowed<>>;
    const std::array hash_rewrites{
        Rewrite{original.borrow().raw_borrow(),
                replacement.borrow().raw_borrow()},
        Rewrite{key.borrow(), replacement_key.borrow()},
        Rewrite{value.borrow(), replacement_value.borrow()}};
    const std::array equality_rewrites{Rewrite{
        replacement.borrow().raw_borrow(), original.borrow().raw_borrow()}};
    struct Observation
    {
        TValue<String> callback;
        std::span<const Rewrite> rewrites;
        bool fired = false;
    } observation{intern(L"rewrite_hash"), hash_rewrites};
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *code,
           uint32_t offset, const PublishedFrameState &record) {
            auto &observed = *static_cast<Observation *>(opaque);
            if(code->name.value() != observed.callback ||
               offset != bytecode_length(Bytecode::Enter))
            {
                return;
            }
            observed.fired = true;
            visit_managed_frame_root_slots(
                *thread, record, [&](HeapReferenceSlot slot) {
                    for(const auto &[from, to]: observed.rewrites)
                    {
                        if(slot.load_pointer() == from.value().as.ptr)
                        {
                            slot.rewrite_pointer(to.value().as.ptr);
                            break;
                        }
                    }
                });
        },
        &observation);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    auto run = [&](const wchar_t *name) {
        return thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(global(name)));
    };
    EXPECT_EQ(Value::None(), run(L"set_entry"));
    EXPECT_TRUE(observation.fired);
    EXPECT_EQ(1u, original.extract()->size());
    EXPECT_EQ(2u, replacement.extract()->size());

    observation = {intern(L"rewrite_equal"), equality_rewrites};
    EXPECT_EQ(Value::from_smi(0), run(L"contains_entry"));
    EXPECT_TRUE(observation.fired);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    auto stored = Dict::get_item_if_present(thread, replacement.borrow(),
                                            replacement_key.borrow());
    ASSERT_FALSE(stored.has_exception());
    EXPECT_TRUE(stored.value().found);
    EXPECT_EQ(replacement_value.value(), stored.value().value);
}

TEST(NativeModuleBuild, DictionaryCApiRestartsAfterEqualityMutation)
{
    test::VmTestContext context;

    EXPECT_EQ(Value::from_smi(99),
              context.run_file(L"from _test_native import dict_new, "
                               L"dict_set_item, dict_get_item\n"
                               L"d = dict_new()\n"
                               L"mutated = False\n"
                               L"class Stored:\n"
                               L"    def __hash__(self):\n"
                               L"        return 7\n"
                               L"    def __eq__(self, other):\n"
                               L"        global mutated\n"
                               L"        if not mutated:\n"
                               L"            mutated = True\n"
                               L"            i = 20\n"
                               L"            while i < 40:\n"
                               L"                dict_set_item(d, i, i)\n"
                               L"                i = i + 1\n"
                               L"        return True\n"
                               L"class Probe:\n"
                               L"    def __hash__(self):\n"
                               L"        return 7\n"
                               L"dict_set_item(d, Stored(), 99)\n"
                               L"dict_get_item(d, Probe())[1]\n"));
}

static void
expect_native_import_error_and_uncached(test::VmTestContext &context,
                                        const wchar_t *module_name,
                                        const wchar_t *expected_message)
{
    Value *frontier = context.thread()->clover_frame_frontier();
    PublishedFrameState publication = context.thread()->published_frame();
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(module_name);
    Value imported = import_module_absolute(context.thread(), name);
    EXPECT_TRUE(imported.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"ImportError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(expected_message,
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(exception))));
    EXPECT_FALSE(sys_modules_contains(context, name));
    EXPECT_EQ(frontier, context.thread()->clover_frame_frontier());
    EXPECT_EQ(publication.resume_pc,
              context.thread()->published_frame().resume_pc);
    EXPECT_EQ(publication.frame_pointer,
              context.thread()->published_frame().frame_pointer);
}

TEST(NativeModuleBuild, ImportingNativeExtensionWithoutInitSymbolRaises)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> name = context.vm().get_or_create_interned_string_value(
        L"_test_native_missing_symbol");
    Value imported = import_module_absolute(context.thread(), name);
    EXPECT_TRUE(imported.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"ImportError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"native module '_test_native_missing_symbol' does not export "
              L"'clover_module_init__test_native_missing_symbol'",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(exception))));
    EXPECT_FALSE(sys_modules_contains(context, name));
}

TEST(NativeModuleBuild, AddValuePropagatesExceptionMarker)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> name = context.vm().get_or_create_interned_string_value(
        L"_test_native_bad_value");
    Value imported = import_module_absolute(context.thread(), name);
    EXPECT_TRUE(imported.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"OverflowError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"test native overflow",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(exception))));
    EXPECT_FALSE(sys_modules_contains(context, name));
}

TEST(NativeModuleBuild, ValueConsumersPreservePropagatedErrorHandles)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"_test_native");
    Value imported = import_module_absolute(context.thread(), module_name);
    ASSERT_TRUE(has_native_layout<ModuleObject>(imported));
    Value function = imported.get_ptr<ModuleObject>()->get_own_property(
        context.vm().get_or_create_interned_string_value(
            L"propagated_error_consumers"));
    ASSERT_TRUE(has_native_layout<Function>(function));

    Value result = context.thread()->call_clovervm_function(
        TValue<Function>::from_value_assumed(function));
    EXPECT_TRUE(result.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"OverflowError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"test native overflow",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(exception))));
}

TEST(NativeModuleBuild, InitFailureWithoutExceptionRaisesImportError)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    expect_native_import_error_and_uncached(
        context, L"_test_native_fail_no_exception",
        L"native module init failed without setting an exception for "
        L"'_test_native_fail_no_exception'");
}

TEST(NativeModuleBuild, InitSuccessWithExceptionRaisesSystemError)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> name = context.vm().get_or_create_interned_string_value(
        L"_test_native_success_with_exception");
    Value imported = import_module_absolute(context.thread(), name);
    EXPECT_TRUE(imported.is_exception_marker());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"SystemError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(L"native module init returned success with an exception set for "
              L"'_test_native_success_with_exception'",
              std::wstring(string_as_wchar_t(
                  cl::test::native_exception_message(exception))));
    EXPECT_FALSE(sys_modules_contains(context, name));
}

TEST(NativeModuleBuild, SignedIntegerApiRoundTripsFullInt64Range)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    const int64_t inputs[] = {0,
                              value_smi_min,
                              value_smi_max,
                              value_smi_min - 1,
                              value_smi_max + 1,
                              std::numeric_limits<int64_t>::min(),
                              std::numeric_limits<int64_t>::max()};
    for(int64_t input: inputs)
    {
        Value slots[3] = {Value::not_present(), Value::not_present(),
                          Value::not_present()};
        clover_context ctx{context.thread(), slots, slots + 3};
        clover_handle handle = clover_int_from_int64(&ctx, input);
        ASSERT_FALSE(resolve_handle(handle).is_exception_marker());
        EXPECT_EQ(input >= value_smi_min && input <= value_smi_max,
                  resolve_handle(handle).is_smi());
        int64_t output = 0;
        EXPECT_EQ(CLOVER_STATUS_OK, clover_int_as_int64(&ctx, handle, &output));
        EXPECT_EQ(input, output);
        EXPECT_FALSE(context.thread()->has_pending_exception());
    }
}

TEST(NativeModuleBuild, UnsignedIntegerApiPreservesFullUint64Range)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    const uint64_t inputs[] = {
        0,
        static_cast<uint64_t>(value_smi_max),
        static_cast<uint64_t>(value_smi_max) + 1,
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max()),
        uint64_t{1} << 63,
        std::numeric_limits<uint64_t>::max()};
    for(uint64_t input: inputs)
    {
        Value slots[3] = {Value::not_present(), Value::not_present(),
                          Value::not_present()};
        clover_context ctx{context.thread(), slots, slots + 3};
        clover_handle handle = clover_int_from_uint64(&ctx, input);
        Value value = resolve_handle(handle);
        ASSERT_FALSE(value.is_exception_marker());
        EXPECT_EQ(input <= static_cast<uint64_t>(value_smi_max),
                  value.is_smi());
        std::wstring decimal =
            value.is_smi()
                ? std::to_wstring(value.get_smi())
                : bigint_to_decimal_string(value.get_ptr<BigInt>()->view());
        EXPECT_EQ(std::to_wstring(input), decimal);
        uint64_t unsigned_output = 0;
        EXPECT_EQ(CLOVER_STATUS_OK,
                  clover_int_as_uint64(&ctx, handle, &unsigned_output));
        EXPECT_EQ(input, unsigned_output);
        int64_t output = 42;
        if(input <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        {
            EXPECT_EQ(CLOVER_STATUS_OK,
                      clover_int_as_int64(&ctx, handle, &output));
            EXPECT_EQ(static_cast<int64_t>(input), output);
        }
        else
        {
            EXPECT_EQ(CLOVER_STATUS_ERROR,
                      clover_int_as_int64(&ctx, handle, &output));
            EXPECT_EQ(0, output);
            ASSERT_TRUE(context.thread()->has_pending_exception());
            EXPECT_EQ(
                context.thread()->class_for_builtin_name(L"OverflowError"),
                context.thread()
                    ->pending_exception_object()
                    .extract()
                    ->get_shape()
                    ->get_class());
            context.thread()->clear_pending_exception();
        }
    }
}

TEST(NativeModuleBuild, UnsignedIntegerApiRejectsNegativeOverflowAndNonIntegers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t digits[] = {0, 0, 1};
    Expected<Value> too_large =
        finalize_bigint(context.thread(), ConstBigIntView{3, 1, digits});
    ASSERT_TRUE(too_large.has_value());
    Expected<Value> negative_bigint = int_value_from_int64(
        context.thread(), std::numeric_limits<int64_t>::min());
    ASSERT_TRUE(negative_bigint.has_value());
    const Value inputs[] = {Value::from_smi(-1), negative_bigint.value(),
                            too_large.value(), Value::None()};
    for(Value input: inputs)
    {
        Value slots[3] = {Value::not_present(), Value::not_present(),
                          Value::not_present()};
        clover_context ctx{context.thread(), slots, slots + 3};
        clover_handle handle = allocate_handle(&ctx, input);
        uint64_t output = 42;
        EXPECT_EQ(CLOVER_STATUS_ERROR,
                  clover_int_as_uint64(&ctx, handle, &output));
        EXPECT_EQ(0u, output);
        ASSERT_TRUE(context.thread()->has_pending_exception());
        EXPECT_EQ(context.thread()->class_for_builtin_name(
                      input == Value::None() ? L"TypeError" : L"OverflowError"),
                  context.thread()
                      ->pending_exception_object()
                      .extract()
                      ->get_shape()
                      ->get_class());
        context.thread()->clear_pending_exception();
    }
}
