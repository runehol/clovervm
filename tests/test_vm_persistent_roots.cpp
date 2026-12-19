#include "builtin_types/dict.h"
#include "gc/clover_heap_adapter.h"
#include "gc_test_helpers.h"
#include "memory/root.h"
#include "object_model/function.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using namespace cl;

namespace
{
    constexpr size_t table_count =
        static_cast<size_t>(OperatorDispatchTableId::Count);

    bool vm_has_root(VirtualMachine &vm, HeapObject *target)
    {
        bool found = false;
        vm.visit_persistent_root_slots([&](HeapReferenceSlot slot) {
            found |= slot.load_pointer() == target;
        });
        return found;
    }

    using SavedRoots = std::vector<std::pair<HeapReferenceSlot, HeapObject *>>;

    void restore_vm_roots(const SavedRoots &originals)
    {
        // These VM field/backing-array cells stay address-stable throughout
        // each test. Save only changed cells and restore them directly, without
        // depending on enumeration order. Restore before managed execution.
        for(const auto &[slot, original]: originals)
            slot.rewrite_pointer(original);
    }

    std::vector<Function *> helper_functions(VirtualMachine &vm)
    {
        return {vm.hash_value_helper_function().extract(),
                vm.test_equal_helper_function().extract(),
                vm.ordering_helper_function(OrderingOp::Less).extract(),
                vm.ordering_helper_function(OrderingOp::LessEqual).extract(),
                vm.ordering_helper_function(OrderingOp::Greater).extract(),
                vm.ordering_helper_function(OrderingOp::GreaterEqual).extract(),
                vm.enumerate_call_function().extract(),
                vm.iterable_to_exact_tuple_function().extract(),
                vm.iterable_to_exact_list_function().extract(),
                vm.bytearray_snapshot_function().extract(),
                vm.dict_insert_if_absent_known_hash_function().extract(),
                vm.call_keyword_error_function().extract(),
                vm.call_keyword_merge_function().extract(),
                vm.call_keyword_mapping_function().extract(),
                vm.call_keyword_add_function().extract(),
                vm.list_extend_function().extract(),
                vm.membership_iter_fallback_function().extract(),
                vm.membership_sequence_fallback_function().extract()};
    }
}  // namespace

TEST(VMPersistentRoots, DunderNamesAreCanonicalAndRooted)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    constexpr std::pair<DunderName, const wchar_t *> names[] = {
        {DunderName::Get, L"__get__"},
        {DunderName::Set, L"__set__"},
        {DunderName::Delete, L"__delete__"},
        {DunderName::SetName, L"__set_name__"},
        {DunderName::New, L"__new__"},
        {DunderName::Init, L"__init__"},
        {DunderName::Call, L"__call__"},
        {DunderName::Str, L"__str__"},
        {DunderName::Repr, L"__repr__"},
        {DunderName::Bytes, L"__bytes__"},
        {DunderName::Iter, L"__iter__"},
        {DunderName::Next, L"__next__"},
        {DunderName::Class, L"__class__"},
        {DunderName::Context, L"__context__"},
    };
    static_assert(std::size(names) == static_cast<size_t>(DunderName::Count));
    for(auto [id, spelling]: names)
    {
        auto name = vm.dunder_name(id);
        EXPECT_EQ(name, vm.get_or_create_interned_string_value(spelling));
        EXPECT_TRUE(vm_has_root(vm, name.extract()));
    }
}

TEST(VMPersistentRoots, PopulatedCachesAreRootedAndReused)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    const VirtualMachine &initialized_vm = vm;
    auto *original_map = initialized_vm.os_error_errno_map().extract();
    EXPECT_TRUE(vm_has_root(vm, original_map));

    ThreadState::ActivationScope activation(context.thread());
    auto adapter = vm.clover_function_entry_adapter(
        context.thread(), MaxCloverFunctionEntryAdapterArgs);
    ASSERT_FALSE(adapter.has_exception());
    EXPECT_TRUE(vm_has_root(vm, adapter.value()));

    auto cached_adapter = vm.clover_function_entry_adapter(
        context.thread(), MaxCloverFunctionEntryAdapterArgs);
    ASSERT_FALSE(cached_adapter.has_exception());
    EXPECT_EQ(adapter.value(), cached_adapter.value());
    EXPECT_EQ(original_map, initialized_vm.os_error_errno_map().extract());
}

TEST(VMPersistentRoots, DictionaryAndModuleBorrowsFollowPersistentSlotRewrites)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    ThreadState::ActivationScope activation(context.thread());
    Borrowed<TValue<Dict>> modules = vm.imported_modules();
    Borrowed<TValue<Dict>> errno_map = vm.os_error_errno_map();

    auto check = [&]<typename T>(Borrowed<TValue<T>> view, T *replacement) {
        T *original = view.extract();
        SavedRoots originals;
        vm.visit_persistent_root_slots([&](HeapReferenceSlot slot) {
            if(slot.load_pointer() == original)
            {
                originals.emplace_back(slot, original);
                slot.rewrite_pointer(replacement);
            }
        });
        EXPECT_EQ(replacement, view.extract());
        restore_vm_roots(originals);
        EXPECT_EQ(original, view.extract());
    };
    check(vm.global_builtins_module(), vm.sys_module().extract());
    check(vm.sys_module(), vm.global_builtins_module().extract());
    check(modules, vm.make_immortal_object_raw<Dict>(context.thread()));
    check(
        errno_map,
        context.thread()->make_object_value<Dict>(context.thread()).extract());
}

TEST(VMPersistentRoots, CachedHelperRewritesAreGetterVisibleAndRCNeutral)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    auto helpers = helper_functions(vm);
    for(Function *source: helpers)
    {
        auto candidate =
            std::find_if(helpers.begin(), helpers.end(), [&](Function *other) {
                return other != source && heap_ptr_is_immortal(other) ==
                                              heap_ptr_is_immortal(source);
            });
        ASSERT_NE(helpers.end(), candidate);
        Function *replacement = *candidate;
        SavedRoots originals;
        // A single source/replacement pair makes the rewrite idempotent even
        // if a cell is visited again through a different view.
        vm.visit_persistent_root_slots([&](HeapReferenceSlot slot) {
            if(slot.load_pointer() == source)
            {
                originals.emplace_back(slot, source);
                slot.rewrite_pointer(replacement);
            }
        });
        auto observed = helper_functions(vm);
        for(size_t index = 0; index < helpers.size(); ++index)
            EXPECT_EQ(helpers[index] == source ? replacement : helpers[index],
                      observed[index]);
        restore_vm_roots(originals);
        EXPECT_EQ(helpers, helper_functions(vm));
    }
}

TEST(VMPersistentRoots, RewritesVMAliasesWithoutTouchingThreadCachesOrMaps)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    ClassObject *original_class = vm.int_class();
    ClassObject *replacement_class = vm.float_class();
    auto name = original_class->get_name();
    Shape *original_shape = vm.exact_dict_general_shape();
    Shape *replacement_shape(
        original_shape->clone_with_flags(original_shape->flags()));
    SavedRoots originals;
    vm.visit_persistent_root_slots([&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == original_class)
        {
            originals.emplace_back(slot, original_class);
            slot.rewrite_pointer(replacement_class);
        }
        else if(slot.load_pointer() == original_shape)
        {
            originals.emplace_back(slot, original_shape);
            slot.rewrite_pointer(replacement_shape);
        }
    });
    EXPECT_EQ(replacement_class, vm.int_class());
    EXPECT_EQ(replacement_class,
              vm.class_for_native_layout(NativeLayoutId::BigInt));
    EXPECT_EQ(replacement_shape, vm.exact_dict_general_shape());
    EXPECT_EQ(original_class,
              thread.class_for_native_layout(NativeLayoutId::BigInt));
    EXPECT_EQ(original_shape, thread.get_exact_dict_general_shape());
    EXPECT_EQ(original_class, vm.builtin_class_by_name(name));
    restore_vm_roots(originals);
    EXPECT_EQ(original_class, vm.int_class());
    EXPECT_EQ(original_class,
              vm.class_for_native_layout(NativeLayoutId::BigInt));
    EXPECT_EQ(original_shape, vm.exact_dict_general_shape());
}

TEST(VMPersistentRoots, DispatchNameRewritesPreserveNativePointersAndScalars)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    auto original_name = vm.get_or_create_interned_string_value(L"__add__");
    auto replacement_name =
        vm.get_or_create_interned_string_value(L"__relocated_add__");
    SavedRoots originals;
    std::array<OperatorDispatchTable, table_count> tables;
    std::array<std::vector<OperatorStep>, table_count> rows;
    bool has_source = false;
    for(size_t index = 0; index < table_count; ++index)
    {
        tables[index] =
            vm.operator_dispatch_table_by_id(static_cast<uint32_t>(index));
        for(size_t row = 0; row < tables[index].n_steps; ++row)
        {
            rows[index].push_back(
                tables[index].step(static_cast<uint8_t>(row)));
            has_source |=
                rows[index].back().dunder_name == original_name.extract();
        }
    }
    ASSERT_TRUE(has_source);
    vm.visit_persistent_root_slots([&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == original_name.extract())
        {
            originals.emplace_back(slot, original_name.extract());
            slot.rewrite_pointer(replacement_name.extract());
        }
    });
    for(size_t index = 0; index < table_count; ++index)
    {
        const auto &table =
            vm.operator_dispatch_table_by_id(static_cast<uint32_t>(index));
        EXPECT_EQ(tables[index].steps, table.steps);
        EXPECT_EQ(tables[index].n_steps, table.n_steps);
        for(size_t row = 0; row < rows[index].size(); ++row)
        {
            const OperatorStep &before = rows[index][row];
            const OperatorStep &after = table.steps[row];
            EXPECT_EQ(before.dunder_name == original_name.extract()
                          ? replacement_name.extract()
                          : before.dunder_name,
                      after.dunder_name);
            EXPECT_EQ(before.action, after.action);
            EXPECT_EQ(before.applicability, after.applicability);
            EXPECT_EQ(before.else_skip, after.else_skip);
            EXPECT_EQ(before.truth_result_kind, after.truth_result_kind);
        }
    }
    EXPECT_EQ(original_name,
              vm.get_or_create_interned_string_value(L"__add__"));
    restore_vm_roots(originals);
}

TEST(VMPersistentRoots, SafepointTraceFollowsVMBuiltinModule)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);

    // Compile and cache the entry adapter before installing the test module.
    CodeObject *code = context.compile_file(L"42\n");
    ASSERT_NE(nullptr, code);
    StackRoot<TValue<CodeObject>> program(&thread,
                                          TValue<CodeObject>::from_oop(code));
    ASSERT_FALSE(vm.clover_function_entry_adapter(&thread, 0).has_exception());

    ModuleObject *original = vm.global_builtins_module().extract();
    auto name = vm.get_or_create_interned_string_value(L"rooted-builtins");
    auto attribute = vm.get_or_create_interned_string_value(L"trace_marker");
    ModuleObject *module =
        context.make_test_module_object(name, Value::from_oop(original));
    Value child = test::make_stable_test_code(thread).raw_value();
    auto stored = module->set_own_property(context.thread(), attribute, child);
    ASSERT_FALSE(stored.has_exception());
    ASSERT_TRUE(stored.value());

    struct TraceExpectation
    {
        ModuleObject *module;
        HeapObject *child;
        bool installed;
        unsigned polls = 0;
    } expected{module, child.as.ptr, true};
    auto check_at_poll = [&] {
        expected.polls = 0;
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &marks) {
                auto &state = *static_cast<TraceExpectation *>(opaque);
                if(++state.polls != 1 && (!state.installed || !state.module))
                    return;
                state.module = static_cast<ModuleObject *>(
                    test::trace_survivor(marks, state.module));
                EXPECT_EQ(state.installed, state.module != nullptr);
                EXPECT_EQ(state.installed, marks.is_marked(state.child));
            },
            &expected);
        vm.request_collection(cl::CollectionKind::Full);
        Value result = thread.run_clovervm_code_object(program.extract());
        EXPECT_EQ(Value::from_smi(42), result);
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_GT(expected.polls, 0u);
    };

    vm.set_global_builtins_module(module);
    check_at_poll();
    ASSERT_NE(nullptr, expected.module);
    ASSERT_EQ(expected.module, vm.global_builtins_module().extract());
    EXPECT_EQ(child, expected.module->get_own_property(attribute));

    vm.set_global_builtins_module(original);
    expected.installed = false;
    check_at_poll();
}
