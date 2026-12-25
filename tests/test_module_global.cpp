#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "bytecode/code_object_builder.h"
#include "import_system/module_global.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"
#include <cstdint>
#include <gtest/gtest.h>

using namespace cl;

static std::wstring module_global_test_string_to_wstring(TValue<String> string)
{
    String *str = string.extract();
    return std::wstring(str->data, size_t(str->count.extract()));
}

static std::wstring module_global_pending_python_error(ThreadState *thread)
{
    EXPECT_EQ(PendingExceptionKind::Object, thread->pending_exception_kind());
    TValue<Exception> exception = thread->pending_exception_object();
    std::wstring result = module_global_test_string_to_wstring(
        exception.extract()->get_shape()->get_class()->get_name());
    std::wstring message = module_global_test_string_to_wstring(
        cl::test::native_exception_message(exception));
    if(!message.empty())
    {
        result += L": ";
        result += message;
    }
    return result;
}

template <typename EmitBody>
static StackHeapRoot<CodeObject>
make_module_global_test_code(test::VmTestContext &context, ModuleObject *module,
                             const wchar_t *code_name, EmitBody emit_body)
{
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(code_name);
    CodeObjectBuilder builder(&context.vm(), nullptr,
                              TValue<ModuleObject>::from_oop(module), nullptr,
                              name);
    emit_body(builder);
    return StackHeapRoot<CodeObject>(context.thread(),
                                     builder.finalize().value());
}

static uint8_t allocate_name_constant(CodeObjectBuilder &builder,
                                      TValue<String> name)
{
    uint32_t name_idx = builder.allocate_constant(name).value();
    assert(name_idx <= UINT8_MAX);
    return uint8_t(name_idx);
}

static ValidityCell *
module_global_test_builtins_lookup_cell(ThreadState *thread,
                                        ModuleObject *module)
{
    ModuleBuiltinsLookup lookup = module->get_module_builtins_lookup(thread);
    assert(lookup.is_module());
    return lookup.lookup_validity_cell;
}

TEST(ModuleGlobal, ReadModuleSlotHitIsCacheable)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(42))
                    .value());

    ModuleGlobalReadDescriptor descriptor =
        resolve_module_global_read_descriptor(context.thread(), module,
                                              global_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_TRUE(descriptor.is_cacheable());
    EXPECT_EQ(ModuleGlobalReadPlanKind::Slot, descriptor.plan.kind);
    EXPECT_EQ(module, descriptor.plan.slot_plan.storage_owner);
    EXPECT_EQ(Value::from_smi(42), descriptor.lookup_value);
    EXPECT_EQ(Value::from_smi(42),
              load_module_global_from_plan(descriptor.plan));
    EXPECT_EQ(module->current_module_globals_validity_cell(),
              descriptor.lookup_validity_cell);
}

TEST(ModuleGlobal, ReadBuiltinsModuleSlotHitIsCacheableAndAttached)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> builtins_name =
        context.vm().get_or_create_interned_string_value(L"builtins");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    ModuleObject *builtins = context.make_test_module_object(
        builtins_name, context.vm().global_builtins_module().raw_value());
    ASSERT_TRUE(builtins
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(7))
                    .value());
    module->set_builtins_binding(context.thread(), Value::from_oop(builtins));

    ModuleGlobalReadDescriptor descriptor =
        resolve_module_global_read_descriptor(context.thread(), module,
                                              global_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_TRUE(descriptor.is_cacheable());
    EXPECT_EQ(ModuleGlobalReadPlanKind::Slot, descriptor.plan.kind);
    EXPECT_EQ(builtins, descriptor.plan.slot_plan.storage_owner);
    EXPECT_EQ(Value::from_smi(7), descriptor.lookup_value);
    EXPECT_EQ(Value::from_smi(7),
              load_module_global_from_plan(descriptor.plan));
    EXPECT_EQ(module->current_module_builtins_validity_cell(),
              descriptor.lookup_validity_cell);
    EXPECT_EQ(1u, builtins->attached_dependent_lookup_validity_cell_count());

    ModuleGlobalReadDescriptor second_descriptor =
        resolve_module_global_read_descriptor(context.thread(), module,
                                              global_name);

    EXPECT_TRUE(second_descriptor.is_found());
    EXPECT_EQ(descriptor.lookup_validity_cell,
              second_descriptor.lookup_validity_cell);
    EXPECT_EQ(1u, builtins->attached_dependent_lookup_validity_cell_count());
}

TEST(ModuleGlobal, NonModuleBuiltinsBindingProducesUncacheablePlan)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    module->set_builtins_binding(context.thread(), Value::from_smi(4));

    ModuleGlobalReadDescriptor descriptor =
        resolve_module_global_read_descriptor(context.thread(), module,
                                              global_name);

    EXPECT_EQ(ModuleGlobalReadStatus::UncacheableBuiltinsObject,
              descriptor.status);
    EXPECT_FALSE(descriptor.is_cacheable());
    EXPECT_EQ(ModuleGlobalReadPlanKind::UncacheableBuiltinsObject,
              descriptor.plan.kind);
    EXPECT_EQ(Value::from_smi(4), descriptor.plan.builtins_object);
    EXPECT_TRUE(load_module_global_from_plan(descriptor.plan).is_not_present());
}

TEST(ModuleGlobal, MissingNameInModuleBuiltinsIsUncacheableMiss)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> builtins_name =
        context.vm().get_or_create_interned_string_value(L"builtins");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    ModuleObject *builtins = context.make_test_module_object(
        builtins_name, context.vm().global_builtins_module().raw_value());
    module->set_builtins_binding(context.thread(), Value::from_oop(builtins));

    ModuleGlobalReadDescriptor descriptor =
        resolve_module_global_read_descriptor(context.thread(), module,
                                              global_name);

    EXPECT_FALSE(descriptor.is_found());
    EXPECT_EQ(ModuleGlobalReadStatus::NotFound, descriptor.status);
    EXPECT_FALSE(descriptor.is_cacheable());
    EXPECT_EQ(ModuleGlobalReadPlanKind::Missing, descriptor.plan.kind);
    EXPECT_EQ(nullptr, descriptor.lookup_validity_cell);
    EXPECT_TRUE(load_module_global_from_plan(descriptor.plan).is_not_present());
}

TEST(ModuleGlobal, StoreExistingModuleSlotIsCacheableAndDoesNotInvalidate)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(1))
                    .value());

    ModuleGlobalWriteDescriptor descriptor =
        resolve_module_global_write_descriptor(context.thread(), module,
                                               global_name);
    ASSERT_TRUE(descriptor.is_found());
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_TRUE(cell->is_valid());

    EXPECT_TRUE(store_module_global_from_plan(
        context.thread(), module, descriptor.plan, Value::from_smi(2)));

    EXPECT_TRUE(cell->is_valid());
    EXPECT_EQ(Value::from_smi(2), module->get_own_property(global_name));
}

TEST(ModuleGlobal, StoreBuiltinsBindingIsUncacheableAndInvalidatesBindingCell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> dunder_builtins =
        context.vm().get_or_create_interned_string_value(L"__builtins__");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    ValidityCell *globals_cell =
        module->get_or_create_module_globals_validity_cell(context.thread());
    ValidityCell *builtins_cell =
        module_global_test_builtins_lookup_cell(context.thread(), module);

    ModuleGlobalWriteDescriptor descriptor =
        resolve_module_global_write_descriptor(context.thread(), module,
                                               dunder_builtins);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_FALSE(descriptor.is_cacheable());
    EXPECT_EQ(ModuleGlobalMutationPlanKind::StoreExisting,
              descriptor.plan.kind);
    EXPECT_EQ(nullptr, descriptor.lookup_validity_cell);

    EXPECT_TRUE(store_module_global_from_plan(
        context.thread(), module, descriptor.plan, Value::from_smi(4)));

    EXPECT_TRUE(globals_cell->is_valid());
    EXPECT_FALSE(builtins_cell->is_valid());
    EXPECT_EQ(Value::from_smi(4), module->get_builtins_binding());
}

TEST(ModuleGlobal, DeleteExistingModuleSlotIsUncacheable)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(1))
                    .value());

    ModuleGlobalDeleteDescriptor descriptor =
        resolve_module_global_delete_descriptor(context.thread(), module,
                                                global_name);
    ASSERT_TRUE(descriptor.is_found());
    EXPECT_FALSE(descriptor.is_cacheable());
    EXPECT_EQ(ModuleGlobalMutationPlanKind::DeleteOwnProperty,
              descriptor.plan.kind);

    EXPECT_TRUE(delete_module_global_from_plan(context.thread(), module,
                                               descriptor.plan));

    EXPECT_TRUE(module->get_own_property(global_name).is_not_present());
}

TEST(ModuleGlobal, UndoLastAddReusesShapeAndSlotWithoutReorderingGlobals)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    auto &vm = context.vm();
    auto *module = context.make_test_module_object(
        vm.get_or_create_interned_string_value(L"module"),
        vm.global_builtins_module().raw_value());
    auto a = vm.get_or_create_interned_string_value(L"a");
    auto b = vm.get_or_create_interned_string_value(L"b");
    ASSERT_TRUE(
        store_module_global(context.thread(), module, a, Value::from_smi(1)));
    Shape *with_a = module->get_shape();
    ASSERT_TRUE(
        store_module_global(context.thread(), module, b, Value::from_smi(2)));
    Shape *with_ab = module->get_shape();
    StorageLocation slot = with_ab->resolve_present_property(b);
    ASSERT_TRUE(slot.is_found());

    for(int i = 0; i < 3; ++i)
    {
        auto *before_delete =
            module->get_or_create_module_globals_validity_cell(
                context.thread());
        ASSERT_TRUE(delete_module_global(context.thread(), module, b));
        EXPECT_FALSE(before_delete->is_valid());
        ASSERT_EQ(with_a, module->get_shape());
        EXPECT_TRUE(module->read_storage_location(slot).is_not_present());

        auto *before_add = module->get_or_create_module_globals_validity_cell(
            context.thread());
        ASSERT_TRUE(store_module_global(context.thread(), module, b,
                                        Value::from_smi(i)));
        EXPECT_FALSE(before_add->is_valid());
        ASSERT_EQ(with_ab, module->get_shape());
        EXPECT_EQ(Value::from_smi(i), module->read_storage_location(slot));
    }

    // Removing an earlier name must still append it on reinsertion.
    ASSERT_TRUE(delete_module_global(context.thread(), module, a));
    ASSERT_TRUE(
        store_module_global(context.thread(), module, a, Value::from_smi(3)));
    Shape *with_ba = module->get_shape();
    EXPECT_LT(with_ba->lookup_descriptor_index(b),
              with_ba->lookup_descriptor_index(a));
    EXPECT_EQ(Value::from_smi(2),
              load_module_global(context.thread(), module, b));
    EXPECT_EQ(Value::from_smi(3),
              load_module_global(context.thread(), module, a));
}

TEST(ModuleGlobal, DeleteMissingModuleSlotIsNotFound)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());

    ModuleGlobalDeleteDescriptor descriptor =
        resolve_module_global_delete_descriptor(context.thread(), module,
                                                global_name);

    EXPECT_FALSE(descriptor.is_found());
    EXPECT_EQ(ModuleGlobalDeleteStatus::NotFound, descriptor.status);
}

TEST(ModuleGlobal, DeleteBuiltinsBindingIsUncacheableAndInvalidatesBindingCell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> dunder_builtins =
        context.vm().get_or_create_interned_string_value(L"__builtins__");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    ValidityCell *globals_cell =
        module->get_or_create_module_globals_validity_cell(context.thread());
    ValidityCell *builtins_cell =
        module_global_test_builtins_lookup_cell(context.thread(), module);

    ModuleGlobalDeleteDescriptor descriptor =
        resolve_module_global_delete_descriptor(context.thread(), module,
                                                dunder_builtins);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_FALSE(descriptor.is_cacheable());
    EXPECT_EQ(ModuleGlobalMutationPlanKind::DeleteOwnProperty,
              descriptor.plan.kind);

    EXPECT_TRUE(delete_module_global_from_plan(context.thread(), module,
                                               descriptor.plan));

    EXPECT_FALSE(globals_cell->is_valid());
    EXPECT_FALSE(builtins_cell->is_valid());
    EXPECT_TRUE(module->get_builtins_binding().is_not_present());
}

TEST(ModuleGlobalBytecode, LoadModuleGlobalReadsModuleSlot)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    StackHeapRoot<ModuleObject> module(
        context.thread(),
        context.make_test_module_object(
            module_name, context.vm().global_builtins_module().raw_value()));
    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(42))
                    .value());

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module.get(), L"<module-global-load-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(42),
              context.thread()->run_clovervm_code_object(code.get()));
    ASSERT_EQ(1u, code->inline_caches.module_global_read_caches.size());
    const ModuleGlobalReadInlineCache &cache =
        code->inline_caches.module_global_read_caches[0];
    EXPECT_TRUE(cache.matches());
    EXPECT_EQ(module.get(), cache.slot.storage_owner);
}

TEST(ModuleGlobalBytecode, LoadModuleGlobalReadsBuiltinsAfterModuleMiss)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> builtins_name =
        context.vm().get_or_create_interned_string_value(L"builtins");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    StackHeapRoot<ModuleObject> builtins(
        context.thread(),
        context.make_test_module_object(
            builtins_name, context.vm().global_builtins_module().raw_value()));
    ASSERT_TRUE(builtins
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(7))
                    .value());
    module->set_builtins_binding(context.thread(),
                                 Value::from_oop(builtins.get()));

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module, L"<module-global-builtin-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(7),
              context.thread()->run_clovervm_code_object(code.get()));
    ASSERT_EQ(1u, code->inline_caches.module_global_read_caches.size());
    const ModuleGlobalReadInlineCache &cache =
        code->inline_caches.module_global_read_caches[0];
    EXPECT_TRUE(cache.matches());
    EXPECT_EQ(builtins.get(), cache.slot.storage_owner);
}

TEST(ModuleGlobalBytecode, LoadModuleGlobalMissingNameRaisesNameError)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"not_present");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module, L"<module-global-missing-load-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    Value result = context.thread()->run_clovervm_code_object(code.get());

    EXPECT_TRUE(result.is_exception_marker());
    ASSERT_EQ(1u, code->inline_caches.module_global_read_caches.size());
    EXPECT_FALSE(code->inline_caches.module_global_read_caches[0].matches());
    EXPECT_STREQ(L"NameError: name 'not_present' is not defined",
                 module_global_pending_python_error(context.thread()).c_str());
    context.thread()->clear_pending_exception();
}

TEST(ModuleGlobalBytecode, LoadGlobalToCommitsOnlyOnSuccess)
{
    test::VmTestContext context;
    Value result = context.run_file(LR"py(
def read():
    value = 9
    try:
        value = target
    except NameError:
        pass
    return value

assert read() == 9
target = 42
assert read() == 42
assert read() == 42
target = 43
assert read() == 43
del target
assert read() == 9
read()
)py");
    EXPECT_EQ(Value::from_smi(9), result);
}

TEST(ModuleGlobalBytecode, StoreModuleGlobalWritesModuleSlot)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    StackHeapRoot<ModuleObject> module(
        context.thread(),
        context.make_test_module_object(
            module_name, context.vm().global_builtins_module().raw_value()));

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module.get(), L"<module-global-store-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_smi(0, 11).value();
            builder.emit_sta_global(0, name_idx).value();
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(11),
              context.thread()->run_clovervm_code_object(code.get()));
    EXPECT_EQ(Value::from_smi(11), module->get_own_property(global_name));
    ASSERT_EQ(1u, code->inline_caches.module_global_mutation_caches.size());
    EXPECT_FALSE(
        code->inline_caches.module_global_mutation_caches[0].matches());

    EXPECT_EQ(Value::from_smi(11),
              context.thread()->run_clovervm_code_object(code.get()));
    const ModuleGlobalMutationInlineCache &cache =
        code->inline_caches.module_global_mutation_caches[0];
    EXPECT_TRUE(cache.matches());
    EXPECT_EQ(module.get(), cache.store_existing.storage_owner);

    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(5))
                    .value());
    EXPECT_EQ(Value::from_smi(11),
              context.thread()->run_clovervm_code_object(code.get()));
    EXPECT_EQ(Value::from_smi(11), module->get_own_property(global_name));
}

TEST(ModuleGlobalBytecode, DeleteModuleGlobalDeletesModuleSlot)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> builtins_name =
        context.vm().get_or_create_interned_string_value(L"builtins");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    StackHeapRoot<ModuleObject> module(
        context.thread(),
        context.make_test_module_object(
            module_name, context.vm().global_builtins_module().raw_value()));
    StackHeapRoot<ModuleObject> builtins(
        context.thread(),
        context.make_test_module_object(
            builtins_name, context.vm().global_builtins_module().raw_value()));
    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(1))
                    .value());
    ASSERT_TRUE(builtins
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(2))
                    .value());
    module->set_builtins_binding(context.thread(),
                                 Value::from_oop(builtins.get()));

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module.get(), L"<module-global-delete-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_del_global(0, name_idx).value();
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(2),
              context.thread()->run_clovervm_code_object(code.get()));
    EXPECT_TRUE(module->get_own_property(global_name).is_not_present());
    EXPECT_EQ(Value::from_smi(2), builtins->get_own_property(global_name));
    ASSERT_EQ(1u, code->inline_caches.module_global_read_caches.size());
    const ModuleGlobalReadInlineCache &cache =
        code->inline_caches.module_global_read_caches[0];
    EXPECT_TRUE(cache.matches());
    EXPECT_EQ(builtins.get(), cache.slot.storage_owner);
}

TEST(ModuleGlobalBytecode, DeleteModuleGlobalMissingNameRaisesNameError)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"not_present");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module, L"<module-global-missing-delete-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_del_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    Value result = context.thread()->run_clovervm_code_object(code.get());

    EXPECT_TRUE(result.is_exception_marker());
    EXPECT_STREQ(L"NameError: name 'not_present' is not defined",
                 module_global_pending_python_error(context.thread()).c_str());
    context.thread()->clear_pending_exception();
}

TEST(ModuleGlobalBytecode, CachedLoadReadsReboundModuleValue)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    StackHeapRoot<ModuleObject> module(
        context.thread(),
        context.make_test_module_object(
            module_name, context.vm().global_builtins_module().raw_value()));
    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(1))
                    .value());

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module.get(), L"<module-global-cached-rebind-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(1),
              context.thread()->run_clovervm_code_object(code.get()));
    ASSERT_TRUE(code->inline_caches.module_global_read_caches[0].matches());

    ASSERT_TRUE(store_module_global(context.thread(), module.get(), global_name,
                                    Value::from_smi(2)));

    EXPECT_EQ(Value::from_smi(2),
              context.thread()->run_clovervm_code_object(code.get()));
    EXPECT_TRUE(code->inline_caches.module_global_read_caches[0].matches());
}

TEST(ModuleGlobalBytecode, CachedModuleLoadInvalidatesAndRevealsBuiltin)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> builtins_name =
        context.vm().get_or_create_interned_string_value(L"builtins");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    StackHeapRoot<ModuleObject> module(
        context.thread(),
        context.make_test_module_object(
            module_name, context.vm().global_builtins_module().raw_value()));
    StackHeapRoot<ModuleObject> builtins(
        context.thread(),
        context.make_test_module_object(
            builtins_name, context.vm().global_builtins_module().raw_value()));
    ASSERT_TRUE(module
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(1))
                    .value());
    ASSERT_TRUE(builtins
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(2))
                    .value());
    module->set_builtins_binding(context.thread(),
                                 Value::from_oop(builtins.get()));

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module.get(), L"<module-global-cached-delete-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(1),
              context.thread()->run_clovervm_code_object(code.get()));
    ValidityCell *module_cell =
        code->inline_caches.module_global_read_caches[0].lookup_validity_cell;
    ASSERT_TRUE(
        delete_module_global(context.thread(), module.get(), global_name));
    EXPECT_FALSE(module_cell->is_valid());

    EXPECT_EQ(Value::from_smi(2),
              context.thread()->run_clovervm_code_object(code.get()));
    EXPECT_TRUE(code->inline_caches.module_global_read_caches[0].matches());
    EXPECT_EQ(
        builtins.get(),
        code->inline_caches.module_global_read_caches[0].slot.storage_owner);
}

TEST(ModuleGlobalBytecode, CachedBuiltinsLoadReadsReboundBuiltinsValue)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> builtins_name =
        context.vm().get_or_create_interned_string_value(L"builtins");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    ModuleObject *module = context.make_test_module_object(
        module_name, context.vm().global_builtins_module().raw_value());
    StackHeapRoot<ModuleObject> builtins(
        context.thread(),
        context.make_test_module_object(
            builtins_name, context.vm().global_builtins_module().raw_value()));
    ASSERT_TRUE(builtins
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(1))
                    .value());
    module->set_builtins_binding(context.thread(),
                                 Value::from_oop(builtins.get()));

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module, L"<module-global-cached-builtin-rebind-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(1),
              context.thread()->run_clovervm_code_object(code.get()));
    ASSERT_TRUE(code->inline_caches.module_global_read_caches[0].matches());

    ASSERT_TRUE(store_module_global(context.thread(), builtins.get(),
                                    global_name, Value::from_smi(2)));

    EXPECT_EQ(Value::from_smi(2),
              context.thread()->run_clovervm_code_object(code.get()));
    EXPECT_TRUE(code->inline_caches.module_global_read_caches[0].matches());
}

TEST(ModuleGlobalBytecode, CachedBuiltinsLoadInvalidatesOnBuiltinsReassignment)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> module_name =
        context.vm().get_or_create_interned_string_value(L"module");
    TValue<String> first_builtins_name =
        context.vm().get_or_create_interned_string_value(L"first_builtins");
    TValue<String> second_builtins_name =
        context.vm().get_or_create_interned_string_value(L"second_builtins");
    TValue<String> global_name =
        context.vm().get_or_create_interned_string_value(L"value");
    StackHeapRoot<ModuleObject> module(
        context.thread(),
        context.make_test_module_object(
            module_name, context.vm().global_builtins_module().raw_value()));
    ModuleObject *first_builtins = context.make_test_module_object(
        first_builtins_name, context.vm().global_builtins_module().raw_value());
    StackHeapRoot<ModuleObject> second_builtins(
        context.thread(),
        context.make_test_module_object(
            second_builtins_name,
            context.vm().global_builtins_module().raw_value()));
    context.vm().request_collection(cl::CollectionKind::Full);
    ASSERT_TRUE(first_builtins
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(1))
                    .value());
    ASSERT_TRUE(second_builtins
                    ->set_own_property(context.thread(), global_name,
                                       Value::from_smi(2))
                    .value());
    module->set_builtins_binding(context.thread(),
                                 Value::from_oop(first_builtins));

    StackHeapRoot<CodeObject> code = make_module_global_test_code(
        context, module.get(), L"<module-global-cached-builtin-reassign-test>",
        [&](CodeObjectBuilder &builder) {
            uint8_t name_idx = allocate_name_constant(builder, global_name);
            builder.emit_lda_global(0, name_idx).value();
            builder.emit_return(0).value();
        });

    EXPECT_EQ(Value::from_smi(1),
              context.thread()->run_clovervm_code_object(code.get()));
    ValidityCell *builtins_cell =
        code->inline_caches.module_global_read_caches[0].lookup_validity_cell;

    module->set_builtins_binding(context.thread(),
                                 Value::from_oop(second_builtins.get()));
    EXPECT_FALSE(builtins_cell->is_valid());

    EXPECT_EQ(Value::from_smi(2),
              context.thread()->run_clovervm_code_object(code.get()));
    EXPECT_TRUE(code->inline_caches.module_global_read_caches[0].matches());
    EXPECT_EQ(
        second_builtins.get(),
        code->inline_caches.module_global_read_caches[0].slot.storage_owner);
}
