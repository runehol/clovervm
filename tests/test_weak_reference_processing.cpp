#include "builtin_types/float.h"
#include "bytecode/code_object.h"
#include "gc/clover_heap_adapter.h"
#include "gc/strong_closure.h"
#include "memory/native_layout_descriptor.h"
#include "object_model/function.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "runtime/expanded_call.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

using namespace cl;

namespace
{
    // Exercise late-only behavior through the same per-unit API used by the
    // collector. This is a test convenience, not a second runtime repair path.
    void
    repair_late_units(HeapObject *owner,
                      absl::FunctionRef<HeapObject *(HeapObject *)> resolver)
    {
        visit_weak_reference_units(owner, [&](WeakRepairUnit unit) {
            gc::WeakRepairResult result =
                unit.try_repair([&](HeapObject *target) {
                    HeapObject *replacement = resolver(target);
                    return replacement != nullptr
                               ? WeakResolution::resolved(replacement)
                               : WeakResolution::dead();
                });
            EXPECT_EQ(gc::WeakRepairResult::Complete, result);
        });
    }

    Value native_handler(ThreadState *, Value value, Value) { return value; }

    class WeakReferenceProcessing : public testing::Test
    {
    protected:
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation{thread};
        OwnedHeapPtr<CodeObject> owner{context.compile_file(L"pass")};
        OwnedHeapPtr<CodeObject> old_code{context.compile_file(L"pass")};
        OwnedHeapPtr<CodeObject> new_code{context.compile_file(L"pass")};
        OwnedHeapPtr<Function> old_function{thread->make_object_raw<Function>(
            TValue<CodeObject>::from_oop(old_code.get()),
            Optional<TValue<String>>::none())};
        OwnedHeapPtr<Function> new_function{thread->make_object_raw<Function>(
            TValue<CodeObject>::from_oop(new_code.get()),
            Optional<TValue<String>>::none())};
        OwnedHeapPtr<ModuleObject> old_module{context.make_test_module_object(
            context.vm().get_or_create_interned_string_value(L"old"),
            Value::None())};
        OwnedHeapPtr<ModuleObject> new_module{context.make_test_module_object(
            context.vm().get_or_create_interned_string_value(L"new"),
            Value::None())};
        OwnedHeapPtr<Shape> old_shape{thread->make_internal_raw<Shape>(
            TValue<ClassObject>::from_oop(context.vm().object_class()), nullptr,
            0, 0, 0, mutable_attribute_shape_flags(), 0)};
        OwnedHeapPtr<Shape> new_shape{
            old_shape.get()->clone_with_flags(old_shape.get()->flags())};
        OwnedHeapPtr<Shape> old_next{
            old_shape.get()->clone_with_flags(old_shape.get()->flags())};
        OwnedHeapPtr<Shape> new_next{
            old_shape.get()->clone_with_flags(old_shape.get()->flags())};
        OwnedHeapPtr<ValidityCell> old_cell{
            thread->make_internal_raw<ValidityCell>(
                ValidityCellDependencyMutability::Mutable)};
        OwnedHeapPtr<ValidityCell> new_cell{
            thread->make_internal_raw<ValidityCell>(
                ValidityCellDependencyMutability::Mutable)};
        Owned<TValue<String>> old_value{
            thread->make_object_value<String>(L"old-value")};
        Owned<TValue<String>> new_value{
            thread->make_object_value<String>(L"new-value")};

        std::array<HeapObject *, 7> sources()
        {
            return {old_code.get(),     old_function.get(), old_module.get(),
                    old_shape.get(),    old_next.get(),     old_cell.get(),
                    old_value.extract()};
        }

        std::array<HeapObject *, 7> destinations()
        {
            return {new_code.get(),     new_function.get(), new_module.get(),
                    new_shape.get(),    new_next.get(),     new_cell.get(),
                    new_value.extract()};
        }

        HeapObject *resolve(HeapObject *pointer, bool reverse = false)
        {
            auto from = reverse ? destinations() : sources();
            auto to = reverse ? sources() : destinations();
            for(size_t idx = 0; idx < from.size(); ++idx)
            {
                if(pointer == from[idx])
                {
                    return to[idx];
                }
            }
            ADD_FAILURE() << "resolver received an inactive or non-heap field";
            return pointer;
        }

        std::vector<WeakRepairUnit> units()
        {
            std::vector<WeakRepairUnit> result;
            gc::CloverHeapAdapter adapter;
            adapter.visit_weak_units(owner.get(), [&](WeakRepairUnit unit) {
                result.push_back(unit);
            });
            return result;
        }

        void rewrite_cache_targets(bool reverse = false)
        {
            if constexpr(UseTracingGC)
            {
                EXPECT_TRUE(units().empty());
                owner.get()->inline_caches.visit_strong_slots(
                    [&](HeapReferenceSlot slot) {
                        slot.rewrite_pointer(
                            resolve(slot.load_pointer(), reverse));
                    });
            }
            else
            {
                repair_late_units(owner.get(), [&](HeapObject *target) {
                    return resolve(target, reverse);
                });
            }
        }

        void populate()
        {
            InlineCacheTables &caches = owner.get()->inline_caches;
            caches = InlineCacheTables{};
            caches.attribute_read_caches.resize(6);
            auto &constant = caches.attribute_read_caches[0];
            constant.receiver_shape = old_shape.get();
            constant.lookup_validity_cell = old_cell.get();
            constant.plan = AttributeReadPlan::constant(old_value.raw_value());
            // This inactive field must not influence constant-plan liveness.
            constant.plan.storage_owner = old_module.get();
            std::array read_kinds{AttributeReadPlanKind::ReceiverSlot,
                                  AttributeReadPlanKind::BindFunctionReceiver,
                                  AttributeReadPlanKind::DataDescriptorGet,
                                  AttributeReadPlanKind::NonDataDescriptorGet,
                                  AttributeReadPlanKind::StaticMethodGet};
            for(size_t idx = 0; idx < read_kinds.size(); ++idx)
            {
                auto &cache = caches.attribute_read_caches[idx + 1];
                cache.receiver_shape = old_shape.get();
                cache.lookup_validity_cell = old_cell.get();
                cache.plan = AttributeReadPlan::from_storage(
                    AttributeReadPlanPath::InstanceClassChain, read_kinds[idx],
                    old_module.get(), {3, StorageKind::Inline});
                cache.plan.constant_or_getter =
                    idx == 0 ? old_value.raw_value()
                             : Value::from_oop(old_function.get());
            }
            caches.attribute_mutation_caches.resize(4);
            caches.attribute_mutation_caches[0].plan =
                AttributeMutationPlan::store_existing(old_module.get(),
                                                      {3, StorageKind::Inline});
            caches.attribute_mutation_caches[1].plan =
                AttributeMutationPlan::add_own_property(
                    old_next.get(), {3, StorageKind::Inline});
            caches.attribute_mutation_caches[2].plan =
                AttributeMutationPlan::delete_own_property(
                    old_next.get(), {3, StorageKind::Inline});
            caches.attribute_mutation_caches[3].plan =
                AttributeMutationPlan::change_class();
            // ChangeClass has no active pointer arm. Detect accidental visits
            // without dereferencing junk or relying on object destruction.
            caches.attribute_mutation_caches[3].plan.next_shape =
                reinterpret_cast<Shape *>(uintptr_t{1});
            for(auto &cache: caches.attribute_mutation_caches)
            {
                cache.receiver_shape = old_shape.get();
                cache.lookup_validity_cell = old_cell.get();
            }
            caches.module_global_read_caches.resize(1);
            caches.module_global_read_caches[0].lookup_validity_cell =
                old_cell.get();
            caches.module_global_read_caches[0].slot = {
                old_module.get(), {3, StorageKind::Inline}};
            caches.module_global_mutation_caches.resize(1);
            caches.module_global_mutation_caches[0].lookup_validity_cell =
                old_cell.get();
            caches.module_global_mutation_caches[0].store_existing =
                ModuleGlobalStoreExistingPlan::make(old_module.get(),
                                                    {3, StorageKind::Inline});
            caches.function_call_caches.resize(1);
            auto &call = caches.function_call_caches[0];
            call.guard =
                CallTargetGuard::exact(old_function.get(), old_cell.get());
            call.function = old_function.get();
            call.code_object = old_code.get();
            call.n_args = 3;
            caches.keyword_call_caches.resize(1);
            auto &keyword = caches.keyword_call_caches[0];
            keyword.guard = CallTargetGuard::receiver_shape(old_shape.get(),
                                                            old_cell.get());
            keyword.receiver_binding = ReceiverBinding::PrependCallable;
            keyword.function = old_function.get();
            keyword.code_object = old_code.get();
            keyword.n_pos_args = 3;
            keyword.n_kw_args = 2;
            keyword.keyword_dest_regs = std::make_unique<int8_t[]>(2);
            keyword.keyword_dest_regs[0] = -2;
            keyword.keyword_dest_regs[1] = -3;
            caches.expanded_call_caches.resize(1);
            auto &expanded = caches.expanded_call_caches[0];
            expanded.guard = call.guard;
            expanded.function = old_function.get();
            expanded.mode = ExpandedCallMode::PureCollector;
            expanded.binding_plan = std::make_unique<ExpandedCallCachedPlan>();
            expanded.binding_plan->positional_count = 3;
            caches.operator_caches.resize(1);
            auto &op = caches.operator_caches[0];
            op.operand_shape_keys[0] = ShapeKey::from_shape(old_shape.get());
            op.operand_shape_keys[1] = ShapeKey::from_shape(old_next.get());
            op.operand_lookup_validity_cells[0] = nullptr;
            op.operand_lookup_validity_cells[1] = old_cell.get();
            op.function = old_function.get();
            op.code_object = old_code.get();
            op.trusted_handler.binary = native_handler;
            op.n_args = 3;
            op.resume_index = 9;
        }
    };

    class WeakCacheRepair : public WeakReferenceProcessing
    {
        void SetUp() override
        {
            if constexpr(UseTracingGC)
                GTEST_SKIP() << "Tracing caches have no weak repair units";
        }
    };
}  // namespace

TEST_F(WeakReferenceProcessing, InvalidGuardMissesUntilReplaced)
{
    auto &call = owner.get()->inline_caches.function_call_caches.emplace_back();
    call.guard = CallTargetGuard::exact(old_function.get(), old_cell.get());
    Value callable = Value::from_oop(old_function.get());
    ASSERT_TRUE(call.guard.matches(callable));
    old_cell.get()->invalidate();

    auto trace = [&] {
        gc::CloverHeapAdapter marks;
        gc::StrongClosure<gc::CloverHeapAdapter> closure(marks);
        closure.add_root_object(owner.get());
        closure.drain();
        return marks;
    };
    auto invalid = trace();
    EXPECT_FALSE(call.guard.matches(callable));
    EXPECT_EQ(UseTracingGC, invalid.is_marked(old_cell.get()));
    EXPECT_EQ(UseTracingGC, invalid.is_marked(old_function.get()));

    call.guard = CallTargetGuard::exact(new_function.get(), new_cell.get());
    auto replaced = trace();
    EXPECT_FALSE(replaced.is_marked(old_cell.get()));
    EXPECT_FALSE(replaced.is_marked(old_function.get()));
    EXPECT_EQ(UseTracingGC, replaced.is_marked(new_cell.get()));
    EXPECT_EQ(UseTracingGC, replaced.is_marked(new_function.get()));
    EXPECT_TRUE(call.guard.matches(Value::from_oop(new_function.get())));
}

TEST_F(WeakReferenceProcessing, RepairsAllCacheFamiliesWithoutOwnershipChanges)
{
    populate();
    auto &caches = owner.get()->inline_caches;
    auto property = caches.attribute_read_caches.back();
    property.plan.kind = AttributeReadPlanKind::ExactPropertyGet;
    caches.attribute_read_caches.push_back(property);
    auto *keyword_storage =
        caches.keyword_call_caches[0].keyword_dest_regs.get();
    auto *plan = caches.expanded_call_caches[0].binding_plan.get();
    std::array<int32_t, 7> source_refs;
    std::array<int32_t, 7> destination_refs;
    for(size_t idx = 0; idx < sources().size(); ++idx)
    {
        source_refs[idx] = sources()[idx]->refcount();
        destination_refs[idx] = destinations()[idx]->refcount();
    }
    size_t zct_size = thread->zero_count_table_size();
    rewrite_cache_targets();
    for(size_t idx = 0; idx < caches.attribute_read_caches.size(); ++idx)
    {
        const auto &cache = caches.attribute_read_caches[idx];
        EXPECT_EQ(new_shape.get(), cache.receiver_shape);
        EXPECT_EQ(new_cell.get(), cache.lookup_validity_cell);
        if(idx == 0)
        {
            EXPECT_EQ(new_value.raw_value(), cache.plan.constant_or_getter);
            EXPECT_EQ(old_module.get(), cache.plan.storage_owner);
        }
        else
        {
            EXPECT_EQ(new_module.get(), cache.plan.storage_owner);
            EXPECT_EQ(idx == 1 ? old_value.raw_value()
                               : Value::from_oop(new_function.get()),
                      cache.plan.constant_or_getter);
            EXPECT_EQ(3, cache.plan.storage_location.physical_idx);
        }
    }
    for(size_t idx = 0; idx < caches.attribute_mutation_caches.size(); ++idx)
    {
        const auto &cache = caches.attribute_mutation_caches[idx];
        EXPECT_EQ(new_shape.get(), cache.receiver_shape);
        EXPECT_EQ(new_cell.get(), cache.lookup_validity_cell);
        if(idx == 0)
            EXPECT_EQ(new_module.get(), cache.plan.storage_owner);
        else if(idx < 3)
            EXPECT_EQ(new_next.get(), cache.plan.next_shape);
        else
            EXPECT_TRUE(cache.plan.is_change_class());
    }
    EXPECT_EQ(new_module.get(),
              caches.module_global_read_caches[0].slot.storage_owner);
    EXPECT_EQ(new_cell.get(),
              caches.module_global_read_caches[0].lookup_validity_cell);
    EXPECT_EQ(
        new_module.get(),
        caches.module_global_mutation_caches[0].store_existing.storage_owner);
    EXPECT_EQ(new_cell.get(),
              caches.module_global_mutation_caches[0].lookup_validity_cell);
    const auto &call = caches.function_call_caches[0];
    EXPECT_EQ(new_function.get(), call.guard.identity);
    EXPECT_EQ(new_function.get(), call.function);
    EXPECT_EQ(new_code.get(), call.code_object);
    EXPECT_EQ(new_cell.get(), call.guard.validity_cell);
    EXPECT_EQ(3u, call.n_args);
    const auto &keyword = caches.keyword_call_caches[0];
    EXPECT_EQ(new_shape.get(), keyword.guard.identity);
    EXPECT_EQ(ReceiverBinding::PrependCallable, keyword.receiver_binding);
    EXPECT_EQ(CallTargetGuardKind::ReceiverShape, keyword.guard.kind);
    EXPECT_EQ(new_function.get(), keyword.function);
    EXPECT_EQ(new_code.get(), keyword.code_object);
    EXPECT_EQ(new_cell.get(), keyword.guard.validity_cell);
    EXPECT_EQ(keyword_storage, keyword.keyword_dest_regs.get());
    EXPECT_EQ(-3, keyword.keyword_dest_regs[1]);
    EXPECT_EQ(2, keyword.n_kw_args);
    const auto &expanded = caches.expanded_call_caches[0];
    EXPECT_EQ(call.guard.identity, expanded.guard.identity);
    EXPECT_EQ(CallTargetGuardKind::ExactCallable, expanded.guard.kind);
    EXPECT_EQ(new_function.get(), expanded.function);
    EXPECT_EQ(new_cell.get(), expanded.guard.validity_cell);
    EXPECT_EQ(plan, expanded.binding_plan.get());
    EXPECT_EQ(ExpandedCallMode::PureCollector, expanded.mode);
    const auto &op = caches.operator_caches[0];
    EXPECT_EQ(ShapeKey::from_shape(new_shape.get()), op.operand_shape_keys[0]);
    EXPECT_EQ(ShapeKey::from_shape(new_next.get()), op.operand_shape_keys[1]);
    EXPECT_EQ(nullptr, op.operand_lookup_validity_cells[0]);
    EXPECT_EQ(new_cell.get(), op.operand_lookup_validity_cells[1]);
    EXPECT_EQ(new_function.get(), op.function);
    EXPECT_EQ(new_code.get(), op.code_object);
    EXPECT_EQ(native_handler, op.trusted_handler.binary);
    EXPECT_EQ(9u, op.resume_index);
    for(size_t idx = 0; idx < sources().size(); ++idx)
    {
        EXPECT_EQ(source_refs[idx], sources()[idx]->refcount());
        EXPECT_EQ(destination_refs[idx], destinations()[idx]->refcount());
    }
    EXPECT_EQ(zct_size, thread->zero_count_table_size());
    // These are simulated relocations, not actual copies. Restore references
    // before allowing ordinary refcount teardown to observe the graph.
    rewrite_cache_targets(true);
}

TEST_F(WeakReferenceProcessing, DescriptorMutationsRewriteBothValues)
{
    auto &caches = owner.get()->inline_caches.attribute_mutation_caches;
    caches.resize(1);
    auto &cache = caches[0];
    auto populate_plan = [&](AttributeMutationPlanKind kind) {
        cache.receiver_shape = old_shape.get();
        cache.lookup_validity_cell = old_cell.get();
        cache.plan = AttributeMutationPlan::descriptor_mutation(
            kind, old_value.raw_value(), Value::from_oop(old_function.get()));
    };

    for(auto kind: {AttributeMutationPlanKind::DescriptorSet,
                    AttributeMutationPlanKind::DescriptorDelete,
                    AttributeMutationPlanKind::ExactPropertySet})
    {
        populate_plan(kind);
        rewrite_cache_targets();
        EXPECT_EQ(new_shape.get(), cache.receiver_shape);
        EXPECT_EQ(new_cell.get(), cache.lookup_validity_cell);
        EXPECT_EQ(new_value.raw_value(), cache.plan.descriptor);
        EXPECT_EQ(Value::from_oop(new_function.get()),
                  cache.plan.descriptor_hook);
    }

    if constexpr(UseTracingGC)
        return;

    for(HeapObject *dead:
        std::array<HeapObject *, 2>{old_value.extract(), old_function.get()})
    {
        populate_plan(AttributeMutationPlanKind::DescriptorSet);
        repair_late_units(owner.get(), [&](HeapObject *object) {
            return object == dead ? nullptr : resolve(object);
        });
        EXPECT_EQ(nullptr, cache.receiver_shape);
        EXPECT_EQ(nullptr, cache.lookup_validity_cell);
    }
}

TEST_F(WeakCacheRepair, DeadTargetsResetWholeEntriesAcrossAllFamilies)
{
    for(HeapObject *dead: sources())
    {
        SCOPED_TRACE(dead);
        populate();
        repair_late_units(owner.get(), [&](HeapObject *object) {
            return object == dead ? nullptr : resolve(object);
        });
        auto &caches = owner.get()->inline_caches;
        bool receiver_dead = dead == old_shape.get() || dead == old_cell.get();
        for(size_t idx = 0; idx < caches.attribute_read_caches.size(); ++idx)
        {
            bool cleared = receiver_dead ||
                           (idx == 0 ? dead == old_value.extract()
                                     : dead == old_module.get()) ||
                           (idx >= 2 && dead == old_function.get());
            const auto &cache = caches.attribute_read_caches[idx];
            EXPECT_EQ(cleared, cache.receiver_shape == nullptr);
            if(cleared)
            {
                EXPECT_EQ(nullptr, cache.lookup_validity_cell);
                EXPECT_EQ(nullptr, cache.plan.storage_owner);
                EXPECT_TRUE(cache.plan.constant_or_getter.is_not_present());
            }
        }
        for(size_t idx = 0; idx < caches.attribute_mutation_caches.size();
            ++idx)
        {
            bool cleared = receiver_dead ||
                           (idx == 0 && dead == old_module.get()) ||
                           ((idx == 1 || idx == 2) && dead == old_next.get());
            const auto &cache = caches.attribute_mutation_caches[idx];
            EXPECT_EQ(cleared, cache.receiver_shape == nullptr);
            if(cleared)
            {
                EXPECT_EQ(nullptr, cache.lookup_validity_cell);
                EXPECT_EQ(AttributeMutationPlanKind::StoreExisting,
                          cache.plan.kind);
                EXPECT_EQ(nullptr, cache.plan.storage_owner);
                EXPECT_EQ(-1, cache.plan.physical_idx);
            }
        }
        bool global_dead = dead == old_cell.get() || dead == old_module.get();
        EXPECT_EQ(global_dead,
                  caches.module_global_read_caches[0].lookup_validity_cell ==
                      nullptr);
        EXPECT_EQ(
            global_dead,
            caches.module_global_mutation_caches[0].lookup_validity_cell ==
                nullptr);
        if(global_dead)
        {
            EXPECT_EQ(nullptr,
                      caches.module_global_read_caches[0].slot.storage_owner);
            EXPECT_EQ(nullptr, caches.module_global_mutation_caches[0]
                                   .store_existing.storage_owner);
        }
        bool call_dead = dead == old_function.get() || dead == old_code.get() ||
                         dead == old_cell.get();
        const auto &call = caches.function_call_caches[0];
        const auto &keyword = caches.keyword_call_caches[0];
        EXPECT_EQ(call_dead, call.function == nullptr);
        bool keyword_dead = call_dead || dead == old_shape.get();
        EXPECT_EQ(keyword_dead, keyword.function == nullptr);
        if(call_dead)
        {
            EXPECT_EQ(nullptr, call.guard.identity);
            EXPECT_EQ(nullptr, call.code_object);
            EXPECT_EQ(nullptr, call.guard.validity_cell);
            EXPECT_EQ(UINT32_MAX, call.n_args);
        }
        if(keyword_dead)
        {
            EXPECT_EQ(nullptr, keyword.guard.identity);
            EXPECT_EQ(nullptr, keyword.code_object);
            EXPECT_EQ(nullptr, keyword.guard.validity_cell);
            EXPECT_EQ(nullptr, keyword.keyword_dest_regs);
            EXPECT_EQ(UINT8_MAX, keyword.n_pos_args);
            EXPECT_EQ(ReceiverBinding::None, keyword.receiver_binding);
            EXPECT_EQ(CallTargetGuardKind::Empty, keyword.guard.kind);
        }
        bool expanded_dead =
            dead == old_function.get() || dead == old_cell.get();
        const auto &expanded = caches.expanded_call_caches[0];
        EXPECT_EQ(expanded_dead, expanded.function == nullptr);
        if(expanded_dead)
        {
            EXPECT_EQ(nullptr, expanded.guard.identity);
            EXPECT_EQ(nullptr, expanded.guard.validity_cell);
            EXPECT_EQ(nullptr, expanded.binding_plan);
            EXPECT_EQ(ExpandedCallMode::General, expanded.mode);
        }
        bool operator_dead = receiver_dead || dead == old_next.get() ||
                             dead == old_function.get() ||
                             dead == old_code.get();
        const auto &op = caches.operator_caches[0];
        EXPECT_EQ(operator_dead, op.empty());
        if(operator_dead)
        {
            EXPECT_FALSE(op.operand_shape_keys[1].is_valid());
            EXPECT_EQ(nullptr, op.operand_lookup_validity_cells[0]);
            EXPECT_EQ(nullptr, op.operand_lookup_validity_cells[1]);
            EXPECT_EQ(nullptr, op.function);
            EXPECT_EQ(nullptr, op.code_object);
            EXPECT_TRUE(op.trusted_handler.is_null());
            EXPECT_EQ(UINT32_MAX, op.resume_index);
        }
        repair_late_units(owner.get(), [&](HeapObject *object) {
            return resolve(object, true);
        });
    }
}

TEST_F(WeakCacheRepair, CallGuardsAndResolvedFunctionsCanDieIndependently)
{
    for(HeapObject *dead:
        std::array<HeapObject *, 2>{old_value.extract(), old_function.get()})
    {
        SCOPED_TRACE(dead);
        populate();
        auto &caches = owner.get()->inline_caches;
        // Constructor-call caches can guard a different object from the
        // resolved function. Test each weak role without invoking the cache.
        caches.function_call_caches[0].guard =
            CallTargetGuard::exact(old_value.extract());
        caches.keyword_call_caches[0].guard =
            CallTargetGuard::exact(old_value.extract());
        caches.expanded_call_caches[0].guard =
            CallTargetGuard::exact(old_value.extract());
        repair_late_units(owner.get(), [&](HeapObject *object) {
            return object == dead ? nullptr : resolve(object);
        });
        EXPECT_EQ(nullptr, caches.function_call_caches[0].guard.identity);
        EXPECT_EQ(nullptr, caches.function_call_caches[0].function);
        EXPECT_EQ(nullptr, caches.keyword_call_caches[0].guard.identity);
        EXPECT_EQ(nullptr, caches.keyword_call_caches[0].function);
        EXPECT_EQ(nullptr, caches.keyword_call_caches[0].keyword_dest_regs);
        EXPECT_EQ(nullptr, caches.expanded_call_caches[0].guard.identity);
        EXPECT_EQ(nullptr, caches.expanded_call_caches[0].function);
        EXPECT_EQ(nullptr, caches.expanded_call_caches[0].binding_plan);
        repair_late_units(owner.get(), [&](HeapObject *object) {
            return resolve(object, true);
        });
    }
}

TEST_F(WeakReferenceProcessing,
       UnmovedTargetsAndNonPointerStatesRemainUnchanged)
{
    populate();
    auto &caches = owner.get()->inline_caches;
    caches.operator_caches[0].operand_shape_keys[0] =
        ShapeKey::from_value(Value::from_smi(7));
    caches.operator_caches[0].operand_shape_keys[1] = ShapeKey{};
    size_t calls = 0;
    auto check = [&](HeapObject *object) {
        ++calls;
        resolve(object);  // Reject inline, sentinel and native bits.
        return object;
    };
    if constexpr(UseTracingGC)
        caches.visit_strong_slots(
            [&](HeapReferenceSlot slot) { check(slot.load_pointer()); });
    else
        repair_late_units(owner.get(), check);
    EXPECT_GT(calls, 0u);
    EXPECT_EQ(ShapeKey::from_value(Value::from_smi(7)),
              caches.operator_caches[0].operand_shape_keys[0]);
    EXPECT_FALSE(caches.operator_caches[0].operand_shape_keys[1].is_valid());
    EXPECT_EQ(old_function.get(),
              caches.function_call_caches[0].guard.identity);
    EXPECT_EQ(old_cell.get(),
              caches.function_call_caches[0].guard.validity_cell);
    EXPECT_EQ(old_function.get(), caches.function_call_caches[0].function);
    caches = InlineCacheTables{};
    caches.function_call_caches.resize(1);
    caches.operator_caches.resize(1);
    caches.attribute_read_caches.emplace_back().plan =
        AttributeReadPlan::constant(Value::from_smi(1));
    if constexpr(UseTracingGC)
        caches.visit_strong_slots([](HeapReferenceSlot) {
            ADD_FAILURE() << "empty or immediate cache slot";
        });
    repair_late_units(owner.get(), [&](HeapObject *object) -> HeapObject * {
        ADD_FAILURE() << "empty cache reached resolver: " << object;
        return nullptr;
    });
    Owned<TValue<Float>> floating(thread->make_object_value<Float>(1));
    repair_late_units(floating.extract(), [&](HeapObject *) -> HeapObject * {
        ADD_FAILURE() << "layout with no weak callback reached resolver";
        return nullptr;
    });
}

TEST_F(WeakReferenceProcessing,
       ShapeBackLinkIsRepairedOrClearedWithoutOwnership)
{
    auto name = context.vm().get_or_create_interned_string_value(L"x");
    Shape *child =
        old_shape.get()->derive_transition(name, ShapeTransitionVerb::Add);
    int32_t old_refs = old_shape.get()->refcount();
    int32_t new_refs = new_shape.get()->refcount();
    size_t zct_size = thread->zero_count_table_size();
    repair_late_units(child,
                      [&](HeapObject *object) { return resolve(object); });
    EXPECT_EQ(new_shape.get(), child->get_previous_shape());
    EXPECT_EQ(new_shape.get(),
              child->lookup_transition(name, ShapeTransitionVerb::Delete));
    EXPECT_EQ(old_refs, old_shape.get()->refcount());
    EXPECT_EQ(new_refs, new_shape.get()->refcount());
    EXPECT_EQ(zct_size, thread->zero_count_table_size());
    repair_late_units(
        child, [&](HeapObject *object) { return resolve(object, true); });
    EXPECT_EQ(old_shape.get(), child->get_previous_shape());
    repair_late_units(child, [&](HeapObject *object) -> HeapObject * {
        EXPECT_EQ(old_shape.get(), object);
        return nullptr;
    });
    EXPECT_EQ(nullptr, child->get_previous_shape());
    EXPECT_EQ(old_refs, old_shape.get()->refcount());
    EXPECT_EQ(new_refs, new_shape.get()->refcount());
    EXPECT_EQ(zct_size, thread->zero_count_table_size());
    repair_late_units(child, [&](HeapObject *) -> HeapObject * {
        ADD_FAILURE() << "cleared back-link reached resolver";
        return nullptr;
    });
    EXPECT_EQ(nullptr,
              child->lookup_transition(name, ShapeTransitionVerb::Delete));
    Shape *fallback =
        child->derive_transition(name, ShapeTransitionVerb::Delete);
    EXPECT_EQ(child, fallback->get_previous_shape());
    EXPECT_FALSE(fallback->resolve_present_property(name).is_found());
    EXPECT_EQ(fallback,
              child->lookup_transition(name, ShapeTransitionVerb::Delete));
}

TEST_F(WeakCacheRepair, ClearingExpandedPlanReleasesOnlyItsStrongOwnership)
{
    populate();
    // Keep this name exclusively in the strong plan, not also in a weak
    // constant-value cache from populate().
    owner.get()->inline_caches.attribute_read_caches.clear();
    auto &expanded = owner.get()->inline_caches.expanded_call_caches[0];
    expanded.binding_plan->keyword_names.emplace_back(old_value.value());
    String *plan_only = thread->make_object_raw<String>(L"plan-only");
    expanded.binding_plan->keyword_names.emplace_back(
        TValue<String>::from_oop(plan_only));
    ASSERT_EQ(cl::test::expected_refcount(2), old_value.extract()->refcount());
    ASSERT_EQ(cl::test::expected_refcount(1), plan_only->refcount());
    repair_late_units(owner.get(), [&](HeapObject *object) -> HeapObject * {
        // A strongly owned keyword is not weak: it must
        // not reach this resolver.
        EXPECT_NE(old_value.extract(), object);
        EXPECT_NE(plan_only, object);
        return object;
    });
    EXPECT_NE(nullptr, expanded.binding_plan);
    EXPECT_EQ(cl::test::expected_refcount(2), old_value.extract()->refcount());
    size_t zct_size = thread->zero_count_table_size();
    repair_late_units(owner.get(), [&](HeapObject *object) {
        return object == old_function.get() ? nullptr : object;
    });
    EXPECT_EQ(nullptr, expanded.binding_plan);
    EXPECT_EQ(nullptr, expanded.guard.identity);
    EXPECT_EQ(cl::test::expected_refcount(1), old_value.extract()->refcount());
    EXPECT_EQ(zct_size + (cl::UseTracingGC ? 0 : 1),
              thread->zero_count_table_size());
    EXPECT_EQ(0, plan_only->refcount());
    EXPECT_EQ(cl::UseTracingGC ? HeapLifecycleState::Normal
                               : HeapLifecycleState::InZct,
              plan_only->lifecycle_state());
    EXPECT_EQ(!cl::UseTracingGC,
              thread->zero_count_table_contains_for_testing(plan_only));
}

TEST_F(WeakReferenceProcessing,
       EnumerationExposesIndividualEntriesWithoutRepair)
{
    populate();
    auto &caches = owner.get()->inline_caches;
    std::vector<void *> expected;
    auto append = [&](auto &table) {
        for(auto &entry: table)
        {
            expected.push_back(&entry);
        }
    };
    append(caches.attribute_read_caches);
    append(caches.attribute_mutation_caches);
    append(caches.module_global_read_caches);
    append(caches.module_global_mutation_caches);
    append(caches.function_call_caches);
    append(caches.keyword_call_caches);
    append(caches.expanded_call_caches);
    append(caches.operator_caches);
    auto *binding = caches.expanded_call_caches[0].binding_plan.get();
    auto *keyword = caches.keyword_call_caches[0].keyword_dest_regs.get();
    auto enumerated = units();
    if constexpr(UseTracingGC)
    {
        EXPECT_TRUE(enumerated.empty());
        return;
    }
    ASSERT_EQ(16u, enumerated.size());
    ASSERT_EQ(expected.size(), enumerated.size());
    for(size_t idx = 0; idx < expected.size(); ++idx)
    {
        EXPECT_EQ(expected[idx], enumerated[idx].address);
        EXPECT_NE(nullptr, enumerated[idx].repair);
    }
    EXPECT_EQ(old_shape.get(), caches.attribute_read_caches[0].receiver_shape);
    EXPECT_EQ(old_value.raw_value(),
              caches.attribute_read_caches[0].plan.constant_or_getter);
    EXPECT_EQ(binding, caches.expanded_call_caches[0].binding_plan.get());
    EXPECT_EQ(keyword, caches.keyword_call_caches[0].keyword_dest_regs.get());
}

TEST_F(WeakCacheRepair, PendingFieldsDoNotShortCircuitAnyCacheFamily)
{
    // Independent counts from populate()'s active arms. Function guards and
    // function targets can be the same object but are distinct weak fields.
    // The function-binding and descriptor read plans have a weak getter.
    constexpr std::array<size_t, 7> expected_calls = {3, 10, 8, 12, 3, 16, 1};
    constexpr std::array<size_t, 7> expected_pending_units = {3, 8,  8, 12,
                                                              3, 16, 1};
    auto targets = sources();
    for(size_t pending = 0; pending < targets.size(); ++pending)
    {
        SCOPED_TRACE(pending);
        populate();
        auto enumerated = units();
        std::array<size_t, 7> calls{};
        std::vector<WeakRepairUnit> deferred;
        for(WeakRepairUnit unit: enumerated)
        {
            gc::WeakRepairResult result =
                unit.try_repair([&](HeapObject *object) {
                    bool found = false;
                    for(size_t idx = 0; idx < targets.size(); ++idx)
                    {
                        if(object == targets[idx])
                        {
                            ++calls[idx];
                            found = true;
                        }
                    }
                    EXPECT_TRUE(found);
                    return object == targets[pending]
                               ? WeakResolution::pending()
                               : WeakResolution::resolved(object);
                });
            if(result == gc::WeakRepairResult::Pending)
            {
                deferred.push_back(unit);
            }
        }
        EXPECT_EQ(expected_calls, calls);
        EXPECT_EQ(expected_pending_units[pending], deferred.size());
        for(WeakRepairUnit unit: deferred)
        {
            EXPECT_EQ(gc::WeakRepairResult::Complete,
                      unit.try_repair([](HeapObject *object) {
                          return WeakResolution::resolved(object);
                      }));
        }
    }
}

TEST_F(WeakCacheRepair, PartialRepairDefersOnlyOneAdjacentEntry)
{
    populate();
    auto enumerated = units();
    auto &caches = owner.get()->inline_caches;
    std::vector<WeakRepairUnit> deferred;
    for(WeakRepairUnit unit: enumerated)
    {
        gc::WeakRepairResult result = unit.try_repair([&](HeapObject *object) {
            if(unit.address == &caches.attribute_read_caches[0] &&
               object == old_shape.get())
            {
                return WeakResolution::pending();
            }
            return WeakResolution::resolved(resolve(object));
        });
        if(result == gc::WeakRepairResult::Pending)
        {
            deferred.push_back(unit);
        }
    }
    ASSERT_EQ(1u, deferred.size());
    EXPECT_EQ(&caches.attribute_read_caches[0], deferred[0].address);
    EXPECT_EQ(old_shape.get(), caches.attribute_read_caches[0].receiver_shape);
    EXPECT_EQ(new_cell.get(),
              caches.attribute_read_caches[0].lookup_validity_cell);
    EXPECT_EQ(new_value.raw_value(),
              caches.attribute_read_caches[0].plan.constant_or_getter);
    EXPECT_EQ(new_shape.get(), caches.attribute_read_caches[1].receiver_shape);
    size_t late_calls = 0;
    EXPECT_EQ(gc::WeakRepairResult::Complete,
              deferred[0].try_repair([&](HeapObject *object) {
                  ++late_calls;
                  EXPECT_TRUE(object == old_shape.get() ||
                              object == new_cell.get() ||
                              object == new_value.extract());
                  return WeakResolution::resolved(
                      object == old_shape.get() ? new_shape.get() : object);
              }));
    EXPECT_EQ(3u, late_calls);
    EXPECT_EQ(new_shape.get(), caches.attribute_read_caches[0].receiver_shape);
    // Restore simulated relocations before ordinary RC teardown.
    repair_late_units(
        owner.get(), [&](HeapObject *object) { return resolve(object, true); });
}

TEST_F(WeakCacheRepair, DeadDominatesPendingAndReleasesExpandedPlan)
{
    populate();
    auto &expanded = owner.get()->inline_caches.expanded_call_caches[0];
    expanded.binding_plan->keyword_names.emplace_back(old_value.value());
    ASSERT_EQ(cl::test::expected_refcount(2), old_value.extract()->refcount());
    auto enumerated = units();
    size_t calls = 0;
    for(WeakRepairUnit unit: enumerated)
    {
        if(unit.address != &expanded)
        {
            continue;
        }
        EXPECT_EQ(gc::WeakRepairResult::Complete,
                  unit.try_repair([&](HeapObject *object) {
                      ++calls;
                      EXPECT_TRUE(object == old_function.get() ||
                                  object == old_cell.get());
                      return object == old_function.get()
                                 ? WeakResolution::pending()
                                 : WeakResolution::dead();
                  }));
    }
    EXPECT_EQ(3u, calls);
    EXPECT_EQ(nullptr, expanded.binding_plan);
    EXPECT_EQ(nullptr, expanded.function);
    EXPECT_EQ(nullptr, expanded.guard.validity_cell);
    EXPECT_EQ(nullptr, expanded.guard.identity);
    EXPECT_EQ(cl::test::expected_refcount(1), old_value.extract()->refcount());
    // Resetting one entry must not invalidate any other stored unit's address.
    for(WeakRepairUnit unit: enumerated)
    {
        EXPECT_EQ(gc::WeakRepairResult::Complete,
                  unit.try_repair([](HeapObject *object) {
                      return WeakResolution::resolved(object);
                  }));
    }
}

TEST_F(WeakReferenceProcessing, ShapeBacklinkCanBeDeferredWithoutMutation)
{
    auto name = context.vm().get_or_create_interned_string_value(L"pending");
    Shape *child =
        old_shape.get()->derive_transition(name, ShapeTransitionVerb::Add);
    std::vector<WeakRepairUnit> enumerated;
    visit_weak_reference_units(
        child, [&](WeakRepairUnit unit) { enumerated.push_back(unit); });
    ASSERT_EQ(1u, enumerated.size());
    size_t calls = 0;
    EXPECT_EQ(gc::WeakRepairResult::Pending,
              enumerated[0].try_repair([&](HeapObject *object) {
                  ++calls;
                  EXPECT_EQ(old_shape.get(), object);
                  return WeakResolution::pending();
              }));
    EXPECT_EQ(1u, calls);
    EXPECT_EQ(old_shape.get(), child->get_previous_shape());
    EXPECT_EQ(gc::WeakRepairResult::Complete,
              enumerated[0].try_repair(
                  [](HeapObject *) { return WeakResolution::dead(); }));
    EXPECT_EQ(nullptr, child->get_previous_shape());
}

TEST_F(WeakReferenceProcessing, LayoutWithoutWeakUnitsDoesNotInvokeVisitor)
{
    Owned<TValue<Float>> value(thread->make_object_value<Float>(1.5));
    visit_weak_reference_units(value.extract(), [&](WeakRepairUnit) {
        ADD_FAILURE() << "layout without weak units invoked visitor";
    });
}

TEST_F(WeakReferenceProcessing, FullCacheClearIncludesKeywordAndExpandedEntries)
{
    populate();
    auto &caches = owner.get()->inline_caches;
    caches.expanded_call_caches[0].binding_plan->keyword_names.emplace_back(
        old_value.value());
    ASSERT_EQ(cl::test::expected_refcount(2), old_value.extract()->refcount());
    caches.clear();
    const auto &keyword = caches.keyword_call_caches[0];
    EXPECT_EQ(nullptr, keyword.guard.identity);
    EXPECT_EQ(nullptr, keyword.function);
    EXPECT_EQ(nullptr, keyword.code_object);
    EXPECT_EQ(nullptr, keyword.guard.validity_cell);
    EXPECT_EQ(nullptr, keyword.keyword_dest_regs);
    EXPECT_EQ(UINT8_MAX, keyword.n_pos_args);
    EXPECT_EQ(ReceiverBinding::None, keyword.receiver_binding);
    EXPECT_EQ(CallTargetGuardKind::Empty, keyword.guard.kind);
    EXPECT_EQ(nullptr, caches.expanded_call_caches[0].binding_plan);
    EXPECT_EQ(cl::test::expected_refcount(1), old_value.extract()->refcount());
}
