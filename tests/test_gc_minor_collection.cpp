#include "builtin_types/dict.h"
#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "builtin_types/weak_reference.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_builder.h"
#include "gc/remembered_set.h"
#include "memory/native_layout_descriptor.h"
#include "memory/root.h"
#include "memory/slab_allocator.h"
#include "native_handle_test_helpers.h"
#include "object_model/attr.h"
#include "object_model/cell.h"
#include "object_model/function.h"
#include "object_model/overflow_slots.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "object_model/vm_array_backing.h"
#include "object_model/weak_validity_cell_array.h"
#include "runtime/exception_object.h"
#include "test_helpers.h"

#include <gtest/gtest.h>
#include <string>

namespace
{
    using namespace cl;

    class VMMinorCollection : public testing::Test
    {
    protected:
        test::VmTestContext context;
        VirtualMachine &vm = context.vm();
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active{thread};
        StackHeapRoot<List> old{thread, thread->make_object_raw<List>()};

        void SetUp() override
        {
            vm.set_allocation_budget_for_testing(0);
            ASSERT_TRUE(context.collect_at_safepoint());
        }

        // The rooted old list distinguishes a minor from a coalesced full.
        bool collect_minor()
        {
            auto *before = old.get();
            vm.request_collection(CollectionKind::Minor);
            return context.run_file(L"42\n") == Value::from_smi(42) &&
                   !vm.safepoint_requests().pending() && old.get() == before;
        }
    };

    TEST_F(VMMinorCollection, ClearsSourceFlagsBeforeResumingAfterMinorAndFull)
    {
        auto check = [&] {
            for(auto *heap: {&thread->young_allocator_for_testing().space(),
                             &thread->value_allocator_for_testing().space(),
                             &vm.old_values_for_testing().space(),
                             &vm.old_heap_for_testing().space()})
                heap->visit_slabs([](const SlabAllocator &slab) {
                    EXPECT_EQ(EvacuationSourceKind::None,
                              slab.evacuation_source());
                });
        };
        ASSERT_TRUE(collect_minor());
        check();
        ASSERT_TRUE(context.collect_at_safepoint());
        check();
    }

    TEST_F(VMMinorCollection, RepairsAliasesAndCyclesAcrossRepeatedStores)
    {
        old->append(thread, Value::None());
        old->append(thread, Value::None());
        ASSERT_TRUE(context.collect_at_safepoint());
        // Compare two successive minors with the same graph under a full.
        for(int round = 0; round < 3; ++round)
        {
            // Only the promoted list backing points into this young cycle.
            auto *child = thread->make_object_raw<List>();
            child->append(thread, Value::from_oop(child));
            child->append(thread, Value::from_oop(old.get()));
            child->append(thread, Value::from_smi(round));
            old->set_item_unchecked(thread, 0, Value::from_oop(child));
            old->set_item_unchecked(thread, 1, Value::from_oop(child));
            if(round < 2)
                ASSERT_TRUE(collect_minor());
            else
                ASSERT_TRUE(context.collect_at_safepoint());

            Value value = old->item_unchecked(0);
            EXPECT_EQ(value, old->item_unchecked(1));
            auto *copy = value.get_ptr<List>();
            ASSERT_NE(child, copy);
            EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
            EXPECT_EQ(value, copy->item_unchecked(0));
            EXPECT_EQ(Value::from_oop(old.get()), copy->item_unchecked(1));
            EXPECT_EQ(Value::from_smi(round), copy->item_unchecked(2));
        }
    }

    // Each fixture has a single backing of the requested layout.
    template <typename Backing> Backing *array_backing(HeapObject *owner)
    {
        Backing *result = nullptr;
        visit_strong_reference_slots(owner, [&](HeapReferenceSlot slot) {
            auto *target = slot.load_pointer();
            if(target && target->native_layout_id() == Backing::native_layout)
            {
                EXPECT_EQ(nullptr, result);
                result = static_cast<Backing *>(target);
            }
        });
        return result;
    }

    int recorded_owner_count(ThreadState *thread, HeapObject *owner)
    {
        int count = 0;
        thread->remembered_set().for_each_owner(
            [&](HeapObject *entry) { count += entry == owner; });
        return count;
    }

    void expect_remembered(ThreadState *thread, HeapObject *owner)
    {
        EXPECT_EQ(HeapGenerationState::OldRemembered,
                  owner->generation_state());
        EXPECT_EQ(1, recorded_owner_count(thread, owner));
    }

    TEST_F(VMMinorCollection, ListExtensionAndGrowthRememberDifferentOwners)
    {
        old->reserve(thread, 3);
        old->append(thread, Value::from_smi(7));
        ASSERT_TRUE(collect_minor());
        auto *storage = array_backing<ValueArrayBacking>(old.get());
        ASSERT_NE(nullptr, storage);
        ASSERT_EQ(HeapGenerationState::Old, storage->generation_state());

        auto *source = thread->make_object_raw<List>();
        auto child = thread->make_object_value<Float>(1.5);
        source->append(thread, child.raw_value());
        source->append(thread, child.raw_value());
        old->extend_from_list(thread, source);
        ASSERT_EQ(storage, array_backing<ValueArrayBacking>(old.get()));
        expect_remembered(thread, storage);
        ASSERT_TRUE(collect_minor());
        Value promoted = old->item_unchecked(1);
        EXPECT_NE(child.raw_value(), promoted);
        EXPECT_EQ(promoted, old->item_unchecked(2));
        EXPECT_EQ(1.5, promoted.get_ptr<Float>()->value());

        // The next append replaces the full backing. Only the list owns
        // the edge to the new storage.
        ASSERT_EQ(HeapGenerationState::Old, old->generation_state());
        old->append(thread, thread->make_object_value<Float>(2.5).raw_value());
        auto *replacement = array_backing<ValueArrayBacking>(old.get());
        ASSERT_NE(storage, replacement);
        expect_remembered(thread, old.get());
        ASSERT_TRUE(collect_minor());
        EXPECT_NE(replacement, array_backing<ValueArrayBacking>(old.get()));
        EXPECT_EQ(Value::from_smi(7), old->item_unchecked(0));
        EXPECT_EQ(promoted, old->item_unchecked(1));
        EXPECT_EQ(promoted, old->item_unchecked(2));
        EXPECT_EQ(2.5, old->item_unchecked(3).get_ptr<Float>()->value());
    }

    TEST_F(VMMinorCollection, DictInsertionRepairsKeysAndValuesAcrossGrowth)
    {
        StackHeapRoot<Dict> dict(thread, thread->make_object_raw<Dict>(thread));
        auto insert = [&](int i) {
            auto key =
                thread->make_object_value<String>(L"key" + std::to_wstring(i));
            dict->string_keyed_insert(
                thread, key,
                thread->make_object_value<Float>(i + 0.5).raw_value());
        };
        for(int i = 0; i < 11; ++i)
            insert(i);
        ASSERT_TRUE(collect_minor());
        auto *storage = array_backing<DictBacking>(dict.get());
        ASSERT_NE(nullptr, storage);
        ASSERT_EQ(HeapGenerationState::Old, storage->generation_state());
        auto generation = dict->table_generation();
        insert(11);
        ASSERT_EQ(generation, dict->table_generation());
        ASSERT_EQ(storage, array_backing<DictBacking>(dict.get()));
        expect_remembered(thread, storage);
        ASSERT_TRUE(collect_minor());

        ASSERT_EQ(HeapGenerationState::Old, dict->generation_state());
        insert(12);
        ASSERT_NE(generation, dict->table_generation());
        ASSERT_NE(storage, array_backing<DictBacking>(dict.get()));
        expect_remembered(thread, dict.get());
        ASSERT_TRUE(collect_minor());
        insert(13);
        expect_remembered(thread, array_backing<DictBacking>(dict.get()));
        ASSERT_TRUE(collect_minor());

        int i = 0;
        for(auto entry: *dict.get())
        {
            auto key =
                thread->make_object_value<String>(L"key" + std::to_wstring(i));
            ASSERT_EQ(HeapGenerationState::Old,
                      entry.key.as.ptr->generation_state());
            ASSERT_EQ(HeapGenerationState::Old,
                      entry.value.as.ptr->generation_state());
            EXPECT_EQ(entry.value, dict->string_keyed_lookup(thread, key));
            EXPECT_EQ(i + 0.5, entry.value.get_ptr<Float>()->value());
            ++i;
        }
        EXPECT_EQ(14, i);
    }

    TEST_F(VMMinorCollection, BulkFillAndSwapRememberTheReceivingStorage)
    {
        // Use the exposed ValueArrays on stable code objects to exercise
        // both sides of the same swap primitive used by list.sort.
        StackHeapRoot<CodeObject> a(thread, context.compile_file(L"pass"));
        StackHeapRoot<CodeObject> b(thread, context.compile_file(L"pass"));
        auto &left = a->function_keyword_remap.keyword_bindable_names;
        auto &right = b->function_keyword_remap.keyword_bindable_names;
        left.reserve(thread, a.get(), 3);
        ASSERT_TRUE(collect_minor());
        auto *storage = array_backing<ValueArrayBacking>(a.get());
        ASSERT_NE(nullptr, storage);
        ASSERT_EQ(HeapGenerationState::Old, storage->generation_state());
        auto name = thread->make_object_value<String>(L"filled");
        left.resize(thread, a.get(), 3, name.raw_value());
        expect_remembered(thread, storage);
        ASSERT_TRUE(collect_minor());
        EXPECT_NE(name.raw_value(), left[0]);
        EXPECT_EQ(left[0], left[1]);
        EXPECT_EQ(left[0], left[2]);

        // Grow one side at a time so the receiving owner has no record
        // from allocation or reserve that could mask a missing barrier.
        left.reserve(thread, a.get(), 4);
        ASSERT_EQ(HeapGenerationState::Old, b->generation_state());
        left.swap(thread, a.get(), right, b.get());
        expect_remembered(thread, b.get());
        ASSERT_TRUE(collect_minor());
        ASSERT_EQ(3u, right.size());
        EXPECT_EQ(
            HeapGenerationState::Old,
            array_backing<ValueArrayBacking>(b.get())->generation_state());

        right.reserve(thread, b.get(), 5);
        ASSERT_EQ(HeapGenerationState::Old, a->generation_state());
        left.swap(thread, a.get(), right, b.get());
        expect_remembered(thread, a.get());
        ASSERT_TRUE(collect_minor());
        ASSERT_EQ(3u, left.size());
        EXPECT_EQ(
            HeapGenerationState::Old,
            array_backing<ValueArrayBacking>(a.get())->generation_state());
        EXPECT_TRUE(string_eq(TValue<String>::from_value_assumed(left[2]),
                              thread->make_object_value<String>(L"filled")));
    }

    TEST_F(VMMinorCollection, OverflowOverwriteAndGrowthRememberDifferentOwners)
    {
        auto *cls = thread->make_internal_raw<ClassObject>(
            thread, vm.get_or_create_interned_string_value(L"NativeList"), 0,
            vm.list_class(), NativeLayoutId::List);
        StackHeapRoot<List> list(thread, thread->make_internal_raw<List>(cls));
        auto name = vm.get_or_create_interned_string_value(L"first");
        ASSERT_TRUE(
            list->set_own_property(thread, name, Value::None()).value());
        ASSERT_TRUE(collect_minor());
        auto *storage = list->overflow_storage.get();
        ASSERT_NE(nullptr, storage);
        ASSERT_EQ(HeapGenerationState::Old, storage->generation_state());
        auto write = resolve_attr_write_descriptor(
            thread, Value::from_oop(list.get()), name);
        ASSERT_TRUE(write.is_found());
        ASSERT_TRUE(store_attr_from_plan(
                        thread, Value::from_oop(list.get()), write.plan,
                        thread->make_object_value<Float>(3.5).raw_value())
                        .value());
        expect_remembered(thread, storage);
        ASSERT_TRUE(collect_minor());
        EXPECT_EQ(3.5, list->get_own_property(name).get_ptr<Float>()->value());

        ASSERT_EQ(HeapGenerationState::Old, list->generation_state());
        auto capacity = storage->get_capacity();
        for(uint32_t i = 1; i < capacity; ++i)
        {
            auto key = vm.get_or_create_interned_string_value(
                L"slot" + std::to_wstring(i));
            ASSERT_TRUE(
                list->set_own_property(thread, key, Value::None()).value());
        }
        ASSERT_EQ(storage, list->overflow_storage.get());
        auto last = vm.get_or_create_interned_string_value(L"last");
        ASSERT_TRUE(list->set_own_property(
                            thread, last,
                            thread->make_object_value<Float>(4.5).raw_value())
                        .value());
        ASSERT_NE(storage, list->overflow_storage.get());
        expect_remembered(thread, list.get());
        ASSERT_TRUE(collect_minor());
        EXPECT_EQ(3.5, list->get_own_property(name).get_ptr<Float>()->value());
        EXPECT_EQ(4.5, list->get_own_property(last).get_ptr<Float>()->value());
    }

    TEST_F(VMMinorCollection, RepairsTransitionNameOnBothStableShapes)
    {
        auto *cls = thread->make_internal_raw<ClassObject>(
            thread, vm.get_or_create_interned_string_value(L"Owner"), 1,
            vm.object_class(), NativeLayoutId::Instance);
        StackHeapRoot<Shape> root(thread, cls->get_instance_root_shape());
        ASSERT_TRUE(collect_minor());
        ASSERT_EQ(HeapGenerationState::Old, root->generation_state());

        auto name = thread->make_object_value<String>(L"dynamic");
        ASSERT_EQ(HeapGenerationState::Young,
                  name.extract()->generation_state());
        auto *next =
            root->derive_transition(thread, name, ShapeTransitionVerb::Add);
        expect_remembered(thread, root.get());
        expect_remembered(thread, next);
        ASSERT_TRUE(collect_minor());

        auto repaired = next->get_property_name(root->present_count());
        ASSERT_NE(name.raw_value(), repaired.raw_value());
        EXPECT_EQ(HeapGenerationState::Old,
                  repaired.extract()->generation_state());
        // Lookup accepts equal strings. Check pointer identity too, including
        // the inverse transition that shares the new descriptor's name.
        auto references = [&](Shape *shape) {
            int count = 0;
            visit_strong_reference_slots(shape, [&](HeapReferenceSlot slot) {
                count += slot.load_pointer() == repaired.extract();
            });
            return count;
        };
        EXPECT_EQ(1, references(root.get()));
        EXPECT_EQ(2, references(next));
        auto probe = thread->make_object_value<String>(L"dynamic");
        EXPECT_EQ(next,
                  root->lookup_transition(probe, ShapeTransitionVerb::Add));
        EXPECT_EQ(root.get(),
                  next->lookup_transition(probe, ShapeTransitionVerb::Delete));
    }

    TEST_F(VMMinorCollection, EveryDiamondDependencyInvalidatesMovedGuards)
    {
        Value result = context.run_file(LR"(
class Top: pass
class Left(Top): pass
class Right(Top): pass
class Bottom(Left, Right): pass
Bottom
)");
        ASSERT_TRUE(has_native_layout<ClassObject>(result));
        StackHeapRoot<ClassObject> bottom(thread,
                                          native_cast<ClassObject>(result));
        // Mutate each branch, the shared ancestor, then the owner itself.
        for(size_t index: {1u, 2u, 3u, 0u})
        {
            StackHeapRoot<ValidityCell> single(
                thread,
                bottom->get_or_create_mro_shape_and_contents_validity_cell(
                    thread));
            StackHeapRoot<ValidityCell> combined(
                thread,
                bottom
                    ->get_or_create_mro_and_metaclass_mro_shape_and_contents_validity_cell(
                        thread));
            ASSERT_TRUE(collect_minor());
            ASSERT_TRUE(context.collect_at_safepoint());
            ASSERT_TRUE(single->is_valid());
            ASSERT_TRUE(combined->is_valid());
            auto *mro = native_cast<Tuple>(bottom->get_mro_value());
            auto *dependency =
                native_cast<ClassObject>(mro->item_unchecked(index));
            ASSERT_TRUE(
                dependency
                    ->set_own_property(
                        thread,
                        vm.get_or_create_interned_string_value(L"changed"),
                        Value::True())
                    .value());
            EXPECT_FALSE(single->is_valid());
            EXPECT_FALSE(combined->is_valid());
        }
    }

    TEST_F(VMMinorCollection, RepairsClassDependenciesOnReuseAndGrowth)
    {
        auto make_class = [&](const wchar_t *name, ClassObject *parent) {
            return thread->make_internal_raw<ClassObject>(
                thread, vm.get_or_create_interned_string_value(name), 1, parent,
                NativeLayoutId::Instance);
        };
        StackHeapRoot<ClassObject> base(thread,
                                        make_class(L"Base", vm.object_class()));
        StackHeapRoot<ClassObject> first(thread,
                                         make_class(L"First", base.get()));
        StackHeapRoot<ClassObject> second(thread,
                                          make_class(L"Second", base.get()));
        first->get_or_create_mro_shape_and_contents_validity_cell(thread);
        ASSERT_TRUE(collect_minor());
        auto *storage = array_backing<WeakValidityCellArrayBacking>(base.get());
        ASSERT_NE(nullptr, storage);
        ASSERT_EQ(1u, storage->capacity());
        ASSERT_EQ(HeapGenerationState::Old, storage->generation_state());
        ASSERT_EQ(HeapGenerationState::Old, first->generation_state());

        // Replace before a collection can compact away the invalid slot.
        first->invalidate_lookup_validity_cells();
        auto *replacement =
            first->get_or_create_mro_shape_and_contents_validity_cell(thread);
        ASSERT_EQ(1u,
                  base->attached_mro_shape_and_contents_validity_cell_count());
        ASSERT_EQ(storage,
                  array_backing<WeakValidityCellArrayBacking>(base.get()));
        expect_remembered(thread, first.get());
        expect_remembered(thread, storage);
        ASSERT_TRUE(collect_minor());
        auto *cell = first->current_mro_shape_and_contents_validity_cell();
        ASSERT_NE(nullptr, cell);
        ASSERT_NE(replacement, cell);
        ASSERT_EQ(cell, storage->at(0));
        ASSERT_TRUE(cell->is_valid());

        ASSERT_EQ(HeapGenerationState::Old, base->generation_state());
        ASSERT_EQ(HeapGenerationState::Old, second->generation_state());
        second->get_or_create_mro_shape_and_contents_validity_cell(thread);
        expect_remembered(thread, second.get());
        expect_remembered(thread, base.get());
        ASSERT_NE(storage,
                  array_backing<WeakValidityCellArrayBacking>(base.get()));
        ASSERT_TRUE(collect_minor());
        auto *grown = array_backing<WeakValidityCellArrayBacking>(base.get());
        ASSERT_NE(nullptr, grown);
        ASSERT_EQ(HeapGenerationState::Old, grown->generation_state());
        ASSERT_EQ(2u,
                  base->attached_mro_shape_and_contents_validity_cell_count());
        auto *other = second->current_mro_shape_and_contents_validity_cell();
        ASSERT_NE(nullptr, other);
        ASSERT_EQ(cell, grown->at(0));
        ASSERT_EQ(other, grown->at(1));
        ASSERT_TRUE(other->is_valid());

        ASSERT_TRUE(base->set_own_property(
                            thread,
                            vm.get_or_create_interned_string_value(L"changed"),
                            Value::True())
                        .value());
        EXPECT_FALSE(cell->is_valid());
        EXPECT_FALSE(other->is_valid());
    }

    TEST_F(VMMinorCollection, SharedEmptyBackingAndRepeatedWeakCompaction)
    {
        auto *empty = vm.empty_validity_cell_array_backing();
        ASSERT_TRUE(heap_ptr_is_immortal(empty));
        ASSERT_EQ(0u, empty->capacity());
        StackHeapRoot<ClassObject> base(
            thread, thread->make_internal_raw<ClassObject>(
                        thread, vm.get_or_create_interned_string_value(L"Base"),
                        1, vm.object_class(), NativeLayoutId::Instance));
        StackHeapRoot<ModuleObject> provider(
            thread, context.make_test_module_object(
                        vm.get_or_create_interned_string_value(L"provider"),
                        vm.global_builtins_module().raw_value()));
        EXPECT_EQ(empty,
                  array_backing<WeakValidityCellArrayBacking>(base.get()));
        EXPECT_EQ(empty,
                  array_backing<WeakValidityCellArrayBacking>(provider.get()));
        base->invalidate_lookup_validity_cells();
        provider->invalidate_module_lookup_validity_cells();
        ASSERT_TRUE(context.collect_at_safepoint());

        auto make_consumer = [&]() {
            return context.make_test_module_object(
                vm.get_or_create_interned_string_value(L"consumer"),
                Value::from_oop(provider.get()));
        };
        StackHeapRoot<ModuleObject> survivor(thread, make_consumer());
        for(int round = 0; round < 3; ++round)
        {
            ASSERT_TRUE(make_consumer()
                            ->get_module_builtins_lookup(thread)
                            .is_module());
            ASSERT_TRUE(
                survivor->get_module_builtins_lookup(thread).is_module());
            auto *storage =
                array_backing<WeakValidityCellArrayBacking>(provider.get());
            ASSERT_NE(empty, storage);
            ASSERT_EQ(2u, storage->size());
            size_t visits = 0;
            visit_weak_reference_units(storage, [&](WeakRepairUnit unit) {
                EXPECT_EQ(gc::WeakRepairResult::Pending,
                          unit.try_repair([&](HeapObject *target) {
                              EXPECT_EQ(storage->at(visits++), target);
                              return WeakResolution::pending();
                          }));
            });
            EXPECT_EQ(2u, visits);
            ASSERT_EQ(2u, storage->size());
            if(round)
                expect_remembered(thread, storage);
            ASSERT_TRUE(collect_minor());
            ASSERT_EQ(
                1u, provider->attached_dependent_lookup_validity_cell_count());
            ASSERT_TRUE(context.collect_at_safepoint());
            storage =
                array_backing<WeakValidityCellArrayBacking>(provider.get());
            ASSERT_EQ(1u, storage->size());
            auto *cell = survivor->current_module_builtins_validity_cell();
            ASSERT_EQ(cell, storage->at(0));
            ASSERT_TRUE(cell->is_valid());
            provider->invalidate_module_lookup_validity_cells();
            EXPECT_FALSE(cell->is_valid());
            EXPECT_EQ(0u, storage->size());
            EXPECT_EQ(storage, array_backing<WeakValidityCellArrayBacking>(
                                   provider.get()));
            EXPECT_EQ(empty,
                      array_backing<WeakValidityCellArrayBacking>(base.get()));
            EXPECT_EQ(0u, empty->size());
        }
    }

    TEST_F(VMMinorCollection, RepairsModuleDependenciesOnReuseAndGrowth)
    {
        StackHeapRoot<ModuleObject> provider(
            thread, context.make_test_module_object(
                        vm.get_or_create_interned_string_value(L"provider"),
                        vm.global_builtins_module().raw_value()));
        auto make_module = [&](const wchar_t *name) {
            return context.make_test_module_object(
                vm.get_or_create_interned_string_value(name),
                Value::from_oop(provider.get()));
        };
        StackHeapRoot<ModuleObject> first(thread, make_module(L"first"));
        StackHeapRoot<ModuleObject> second(thread, make_module(L"second"));
        ASSERT_TRUE(first->get_module_builtins_lookup(thread).is_module());
        ASSERT_TRUE(collect_minor());
        auto *storage =
            array_backing<WeakValidityCellArrayBacking>(provider.get());
        ASSERT_NE(nullptr, storage);
        ASSERT_EQ(1u, storage->capacity());
        ASSERT_EQ(HeapGenerationState::Old, storage->generation_state());
        ASSERT_EQ(HeapGenerationState::Old, first->generation_state());

        first->invalidate_module_builtins_binding_validity_cell();
        auto *replacement =
            first->get_module_builtins_lookup(thread).lookup_validity_cell;
        ASSERT_EQ(1u,
                  provider->attached_dependent_lookup_validity_cell_count());
        ASSERT_EQ(storage,
                  array_backing<WeakValidityCellArrayBacking>(provider.get()));
        expect_remembered(thread, first.get());
        expect_remembered(thread, storage);
        ASSERT_TRUE(collect_minor());
        auto *cell = first->current_module_builtins_validity_cell();
        ASSERT_NE(nullptr, cell);
        ASSERT_NE(replacement, cell);
        ASSERT_EQ(cell, storage->at(0));
        ASSERT_TRUE(cell->is_valid());

        ASSERT_EQ(HeapGenerationState::Old, provider->generation_state());
        ASSERT_EQ(HeapGenerationState::Old, second->generation_state());
        ASSERT_TRUE(second->get_module_builtins_lookup(thread).is_module());
        expect_remembered(thread, second.get());
        expect_remembered(thread, provider.get());
        ASSERT_NE(storage,
                  array_backing<WeakValidityCellArrayBacking>(provider.get()));
        ASSERT_TRUE(collect_minor());
        auto *grown =
            array_backing<WeakValidityCellArrayBacking>(provider.get());
        ASSERT_NE(nullptr, grown);
        ASSERT_EQ(HeapGenerationState::Old, grown->generation_state());
        ASSERT_EQ(2u,
                  provider->attached_dependent_lookup_validity_cell_count());
        auto *other = second->current_module_builtins_validity_cell();
        ASSERT_NE(nullptr, other);
        ASSERT_EQ(cell, grown->at(0));
        ASSERT_EQ(other, grown->at(1));
        ASSERT_TRUE(other->is_valid());

        // Isolate this store from provider recording during backing growth.
        ASSERT_EQ(HeapGenerationState::Old, provider->generation_state());
        auto *globals =
            provider->get_or_create_module_globals_validity_cell(thread);
        expect_remembered(thread, provider.get());
        ASSERT_TRUE(collect_minor());
        auto *repaired = provider->current_module_globals_validity_cell();
        ASSERT_NE(nullptr, repaired);
        ASSERT_NE(globals, repaired);
        ASSERT_TRUE(repaired->is_valid());
        provider->invalidate_module_lookup_validity_cells();
        EXPECT_FALSE(repaired->is_valid());
        EXPECT_FALSE(cell->is_valid());
        EXPECT_FALSE(other->is_valid());
    }

    TEST_F(VMMinorCollection, RepairsAndReplaysCacheOnlyCallTargets)
    {
        StackRoot<> functions(thread, context.run_file(LR"(
def invoke(f):
    return f()
def make_target(result):
    def target():
        return result
    return target
(invoke, make_target)
)"));
        ASSERT_TRUE(has_native_layout<Tuple>(functions.value()));
        ASSERT_TRUE(collect_minor());
        auto *pair = functions.value().get_ptr<Tuple>();
        auto invoke =
            TValue<Function>::from_value_assumed(pair->item_unchecked(0));
        auto make =
            TValue<Function>::from_value_assumed(pair->item_unchecked(1));
        auto *code = invoke.extract()->code_object.extract();
        auto &caches = code->inline_caches.function_call_caches;
        ASSERT_EQ(1u, caches.size());
        const auto &cache = caches[0];
        ASSERT_EQ(CallTargetGuardKind::Empty, cache.guard.kind);

        // The factory returns a fresh closure each time. Only invoke's
        // cache retains it once the call returns.
        for(int result: {41, 42})
        {
            Value expected = Value::from_smi(result);
            Value target = thread->call_clovervm_function(make, expected);
            ASSERT_TRUE(has_native_layout<Function>(target));
            ASSERT_EQ(HeapGenerationState::Young,
                      target.as.ptr->generation_state());
            ASSERT_EQ(HeapGenerationState::Old, code->generation_state());
            ASSERT_EQ(expected, thread->call_clovervm_function(invoke, target));
            ASSERT_EQ(CallTargetGuardKind::ExactCallable, cache.guard.kind);
            ASSERT_EQ(target.as.ptr, cache.guard.identity);
            ASSERT_EQ(target.as.ptr, cache.function);
            expect_remembered(thread, code);

            ASSERT_TRUE(collect_minor());
            ASSERT_NE(nullptr, cache.function);
            ASSERT_NE(target.as.ptr, cache.function);
            ASSERT_EQ(cache.function, cache.guard.identity);
            ASSERT_EQ(HeapGenerationState::Old,
                      cache.function->generation_state());
            Value repaired = Value::from_oop(cache.function);
            ASSERT_TRUE(cache.guard.matches_exact(repaired, 0, cache.n_args));
            EXPECT_EQ(expected,
                      thread->call_clovervm_function(invoke, repaired));
            EXPECT_EQ(HeapGenerationState::Old, code->generation_state());
        }
    }

    TEST_F(VMMinorCollection, CachedAttributeStoreRemembersInstance)
    {
        StackRoot<> inputs(thread, context.run_file(LR"(
class Box:
    pass
box = Box()
box.value = None
def store(obj, value):
    obj.value = value
store(box, 0)
(store, box)
)"));
        ASSERT_TRUE(has_native_layout<Tuple>(inputs.value()));
        ASSERT_TRUE(collect_minor());
        auto *pair = inputs.value().get_ptr<Tuple>();
        auto store =
            TValue<Function>::from_value_assumed(pair->item_unchecked(0));
        Value box = pair->item_unchecked(1);
        auto *code = store.extract()->code_object.extract();
        const auto &caches = code->inline_caches.attribute_mutation_caches;
        ASSERT_EQ(1u, caches.size());
        for(double payload: {3.5, 5.5, 7.5})
        {
            SCOPED_TRACE(payload);
            ASSERT_TRUE(caches[0].matches(box));
            ASSERT_EQ(AttributeMutationPlanKind::StoreExisting,
                      caches[0].plan.kind);
            ASSERT_EQ(StorageKind::Inline, caches[0].plan.storage_kind);
            ASSERT_EQ(HeapGenerationState::Old, box.as.ptr->generation_state());
            ASSERT_EQ(0, recorded_owner_count(thread, box.as.ptr));
            Value child = thread->make_object_value<Float>(payload).raw_value();
            ASSERT_EQ(HeapGenerationState::Young,
                      child.as.ptr->generation_state());
            ASSERT_EQ(Value::None(),
                      thread->call_clovervm_function(store, box, child));
            expect_remembered(thread, box.as.ptr);
            EXPECT_EQ(HeapGenerationState::Old, code->generation_state());

            // The borrowed C++ Value is not scanned. The instance slot is
            // the only managed reference to this freshly allocated child.
            ASSERT_TRUE(collect_minor());
            EXPECT_EQ(0, recorded_owner_count(thread, box.as.ptr));
            Value repaired = box.get_ptr<Object>()->get_own_property(
                vm.get_or_create_interned_string_value(L"value"));
            ASSERT_TRUE(has_native_layout<Float>(repaired));
            EXPECT_NE(child, repaired);
            EXPECT_EQ(HeapGenerationState::Old,
                      repaired.as.ptr->generation_state());
            EXPECT_EQ(payload, repaired.get_ptr<Float>()->value());
        }
    }

    TEST_F(VMMinorCollection, CachedGlobalStoreRemembersModule)
    {
        StackRoot<> function(thread, context.run_file(LR"(
saved = None
def store(value):
    global saved
    saved = value
store(0)
store
)"));
        ASSERT_TRUE(has_native_layout<Function>(function.value()));
        ASSERT_TRUE(collect_minor());
        auto store = TValue<Function>::from_value_assumed(function.value());
        auto *code = store.extract()->code_object.extract();
        auto *module = code->get_defining_module().extract();
        const auto &caches = code->inline_caches.module_global_mutation_caches;
        ASSERT_EQ(1u, caches.size());
        for(double payload: {4.5, 6.5, 8.5})
        {
            SCOPED_TRACE(payload);
            ASSERT_TRUE(caches[0].matches());
            ASSERT_EQ(module, caches[0].store_existing.storage_owner);
            ASSERT_EQ(StorageKind::Inline,
                      caches[0].store_existing.storage_kind);
            ASSERT_EQ(HeapGenerationState::Old, module->generation_state());
            ASSERT_EQ(0, recorded_owner_count(thread, module));
            Value child = thread->make_object_value<Float>(payload).raw_value();
            ASSERT_EQ(HeapGenerationState::Young,
                      child.as.ptr->generation_state());
            ASSERT_EQ(Value::None(),
                      thread->call_clovervm_function(store, child));
            expect_remembered(thread, module);
            EXPECT_EQ(HeapGenerationState::Old, code->generation_state());

            // The module slot is the only managed reference to the child.
            ASSERT_TRUE(collect_minor());
            EXPECT_EQ(0, recorded_owner_count(thread, module));
            Value repaired = module->get_own_property(
                vm.get_or_create_interned_string_value(L"saved"));
            ASSERT_TRUE(has_native_layout<Float>(repaired));
            EXPECT_NE(child, repaired);
            EXPECT_EQ(HeapGenerationState::Old,
                      repaired.as.ptr->generation_state());
            EXPECT_EQ(payload, repaired.get_ptr<Float>()->value());
        }
    }

    TEST_F(VMMinorCollection, NonlocalStoreRepairsSharedClosureCell)
    {
        StackRoot<> functions(thread, context.run_file(LR"(
def make_pair():
    captured = None
    def store(value):
        nonlocal captured
        captured = value
    def read():
        return captured
    return (store, read)
make_pair()
)"));
        ASSERT_TRUE(has_native_layout<Tuple>(functions.value()));
        ASSERT_TRUE(collect_minor());
        auto *pair = functions.value().get_ptr<Tuple>();
        auto store =
            TValue<Function>::from_value_assumed(pair->item_unchecked(0));
        auto read =
            TValue<Function>::from_value_assumed(pair->item_unchecked(1));
        ASSERT_TRUE(store.extract()->closure().has_value());
        auto *cell = store.extract()
                         ->closure()
                         .value()
                         .extract()
                         ->item_unchecked(0)
                         .get_ptr<Cell>();
        ASSERT_EQ(HeapGenerationState::Old, cell->generation_state());
        Value child = thread->make_object_value<Float>(5.5).raw_value();
        ASSERT_EQ(Value::None(), thread->call_clovervm_function(store, child));
        expect_remembered(thread, cell);
        ASSERT_TRUE(collect_minor());
        Value repaired = thread->call_clovervm_function(read);
        ASSERT_TRUE(has_native_layout<Float>(repaired));
        EXPECT_EQ(cell->value(), repaired);
        EXPECT_NE(child, repaired);
        EXPECT_EQ(5.5, repaired.get_ptr<Float>()->value());
    }

    TEST_F(VMMinorCollection, ReinitializationRepairsExceptionPayloadAliases)
    {
        StackRoot<> inputs(thread, context.run_file(LR"(
def replace(exc, value):
    StopIteration.__init__(exc, value)
(replace, StopIteration())
)"));
        ASSERT_TRUE(has_native_layout<Tuple>(inputs.value()));
        ASSERT_TRUE(collect_minor());
        auto *pair = inputs.value().get_ptr<Tuple>();
        auto replace =
            TValue<Function>::from_value_assumed(pair->item_unchecked(0));
        Value exception = pair->item_unchecked(1);
        auto *stop = exception.get_ptr<StopIterationObject>();
        ASSERT_EQ(HeapGenerationState::Old, stop->generation_state());
        Value child = thread->make_object_value<Float>(6.5).raw_value();
        ASSERT_EQ(Value::None(),
                  thread->call_clovervm_function(replace, exception, child));
        expect_remembered(thread, stop);
        auto *args = stop->args.extract();
        ASSERT_EQ(HeapGenerationState::Young, args->generation_state());
        ASSERT_EQ(child, stop->value.value());
        ASSERT_TRUE(collect_minor());
        auto *repaired = stop->args.extract();
        ASSERT_NE(args, repaired);
        ASSERT_EQ(1u, repaired->size());
        Value value = repaired->item_unchecked(0);
        ASSERT_TRUE(has_native_layout<Float>(value));
        EXPECT_NE(child, value);
        EXPECT_EQ(value, stop->value.value());
        EXPECT_EQ(6.5, value.get_ptr<Float>()->value());
    }

    TEST_F(VMMinorCollection, RepairsPublishedBytecodeConstants)
    {
        StackHeapRoot<CodeObject> code(thread, nullptr);
        uint32_t index;
        Value before;
        {
            auto name = vm.get_or_create_interned_string_value(L"<constant>");
            CodeObjectBuilder builder(thread, nullptr,
                                      vm.global_builtins_module().value(),
                                      nullptr, name);
            auto constant = thread->make_object_value<String>(L"constant");
            ASSERT_EQ(HeapGenerationState::Young,
                      constant.extract()->generation_state());
            before = constant.raw_value();
            index = builder.allocate_constant(constant).value();
            builder.emit_lda_constant(0, index).value();
            builder.emit_return(0).value();
            code = builder.finalize().value();
        }
        // Only the finalized code's constant table retains the string.
        expect_remembered(thread, code.get());
        ASSERT_TRUE(collect_minor());
        EXPECT_EQ(HeapGenerationState::Old, code->generation_state());
        Value repaired = code->constant_table.at(index).value();
        ASSERT_NE(before, repaired);
        ASSERT_TRUE(has_native_layout<String>(repaired));
        EXPECT_EQ(HeapGenerationState::Old,
                  repaired.as.ptr->generation_state());
        EXPECT_EQ(L"constant",
                  string_view(TValue<String>::from_value_assumed(repaired)));
        EXPECT_EQ(repaired, thread->run_clovervm_code_object(code.get()));
    }

    TEST_F(VMMinorCollection, ScansRetiredThreadRecordsAndNursery)
    {
        auto *departing = vm.make_new_thread();
        auto &records = departing->remembered_set();
        auto *value = departing->make_object_raw<Float>(17.25);
        old->append(departing, Value::from_oop(value));
        ASSERT_FALSE(records.empty());
        vm.pop_thread_for_testing();
        ASSERT_TRUE(collect_minor());
        EXPECT_TRUE(records.empty());
        auto *copy = old->item_unchecked(0).get_ptr<Float>();
        ASSERT_NE(value, copy);
        EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
        EXPECT_EQ(17.25, copy->value());
    }

    TEST_F(VMMinorCollection, RepairsStableOverflowSlotsAndImmortalOwners)
    {
        test::NativeHandleRootRegion region(thread);
        auto handles = region.make_context();
        for(size_t i = 0; i < native_handle_detail::frame_handle_cell_count - 1;
            ++i)
            (void)allocate_handle(&handles, Value::None());
        auto *chunk = handles.current_chunk;
        ASSERT_NE(nullptr, chunk);
        ASSERT_TRUE(collect_minor());
        ASSERT_EQ(HeapGenerationState::Old, chunk->generation_state());

        auto *value = thread->make_object_raw<Float>(2.5);
        auto handle = allocate_handle(&handles, Value::from_oop(value));
        StackHeapRoot<List> immortal(thread,
                                     vm.make_immortal_object_raw<List>());
        auto *other = thread->make_object_raw<Float>(42.0);
        immortal->append(thread, Value::from_oop(other));
        ASSERT_EQ(HeapGenerationState::OldRemembered,
                  immortal->generation_state());
        ASSERT_TRUE(collect_minor());
        EXPECT_EQ(HeapGenerationState::Old, chunk->generation_state());
        auto *copy = resolve_handle(handle).get_ptr<Float>();
        ASSERT_NE(value, copy);
        EXPECT_EQ(2.5, copy->value());
        EXPECT_EQ(HeapGenerationState::Old, immortal->generation_state());
        auto *other_copy = immortal->item_unchecked(0).get_ptr<Float>();
        ASSERT_NE(other, other_copy);
        EXPECT_EQ(42.0, other_copy->value());
    }

    TEST_F(VMMinorCollection, RepairsYoungWeakTargetsAndDefersOldDeathToFull)
    {
        StackHeapRoot<Instance> target(
            thread, thread->make_internal_raw<Instance>(vm.object_class()));
        StackHeapRoot<WeakReference> ref(
            thread, thread->make_object_raw<WeakReference>(target.get()));
        auto *dead = thread->make_internal_raw<Instance>(vm.object_class());
        StackHeapRoot<WeakReference> weak_only(
            thread, thread->make_object_raw<WeakReference>(dead));
        // A remembered weak slot also needs late repair before set reset.
        StackHeapRoot<WeakReference> immortal(
            thread, vm.make_immortal_object_raw<WeakReference>(dead));
        auto *before = target.get();
        ASSERT_TRUE(collect_minor());
        ASSERT_NE(before, target.get());
        EXPECT_EQ(Value::from_oop(target.get()), ref->dereference());
        EXPECT_EQ(Value::None(), weak_only->dereference());
        EXPECT_EQ(Value::None(), immortal->dereference());
        EXPECT_EQ(HeapGenerationState::Old, immortal->generation_state());

        Value promoted = ref->dereference();
        target = nullptr;
        ASSERT_TRUE(collect_minor());
        EXPECT_EQ(promoted, ref->dereference());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(Value::None(), ref->dereference());
    }

    TEST_F(VMMinorCollection, WeaklyReachableOldOwnerRetainsYoungChild)
    {
        auto *cls = thread->make_internal_raw<ClassObject>(
            thread, vm.get_or_create_interned_string_value(L"Owner"), 1,
            vm.object_class(), NativeLayoutId::Instance);
        auto name = vm.get_or_create_interned_string_value(L"child");
        StackHeapRoot<Instance> owner(thread,
                                      thread->make_internal_raw<Instance>(cls));
        ASSERT_TRUE(owner->add_own_property(thread, name, Value::None()));
        StackHeapRoot<WeakReference> ref(
            thread, thread->make_object_raw<WeakReference>(owner.get()));
        ASSERT_TRUE(collect_minor());
        auto *child = thread->make_object_raw<Float>(3.5);
        ASSERT_TRUE(owner
                        ->set_existing_own_property(thread, name,
                                                    Value::from_oop(child))
                        .value());
        owner = nullptr;

        ASSERT_TRUE(collect_minor());
        ASSERT_FALSE(ref->dereference().is_none());
        auto *retained = ref->dereference().get_ptr<Instance>();
        auto *copy = retained->get_own_property(name).get_ptr<Float>();
        ASSERT_NE(child, copy);
        EXPECT_EQ(3.5, copy->value());
        EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(Value::None(), ref->dereference());
    }

    TEST_F(VMMinorCollection, MinorPreservesStablePressureAcrossCursorRebuilds)
    {
        StackHeapRoot<CodeObject> code(thread, context.compile_file(L"42\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        for(int live_threads: {1, 2})
        {
            // Acquire both threads' nursery slabs before measuring stable
            // pressure.
            auto *fresh = vm.make_new_thread();
            auto *other = vm.make_new_thread();
            vm.set_allocation_budget_for_testing(2 * DefaultSlabSize);
            // The new thread's first stable slot acquires a fresh slab.
            (void)other->make_internal_raw<HandleChunk>();
            if(live_threads == 1)
                vm.pop_thread_for_testing();

            auto *before = old.get();
            for(int i = 0; i < 2; ++i)
            {
                vm.request_collection(CollectionKind::Minor);
                ASSERT_EQ(Value::from_smi(42),
                          thread->run_clovervm_code_object(code.get()));
                ASSERT_EQ(before, old.get());
                ASSERT_FALSE(vm.safepoint_requests().pending());
            }

            // A second stable slab crosses only if the first charge survived.
            ASSERT_FALSE(vm.safepoint_requests().pending());
            (void)fresh->make_internal_raw<HandleChunk>();
            ASSERT_TRUE(vm.safepoint_requests().requested(
                SafepointAction::AllocationPressure));
            ASSERT_EQ(Value::from_smi(42),
                      thread->run_clovervm_code_object(code.get()));
            EXPECT_NE(before, old.get());
            EXPECT_FALSE(vm.safepoint_requests().pending());
        }
    }

    TEST_F(VMMinorCollection, NurseryPressureEscalatesThenRestarts)
    {
        StackHeapRoot<CodeObject> code(thread, context.compile_file(L"42\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        vm.set_allocation_budget_for_testing(DefaultSlabSize);
        const auto &stats = vm.collection_statistics();
        auto initial = stats.total.count;
        for(unsigned i = 0; i < 10; ++i)
        {
            auto *before = old.get();
            thread->young_allocator_for_testing().allocate(DefaultSlabSize);
            ASSERT_TRUE(vm.safepoint_requests().pending());
            ASSERT_EQ(Value::from_smi(42),
                      thread->run_clovervm_code_object(code.get()));
            ASSERT_EQ(initial + i + 1, stats.total.count);
            EXPECT_EQ(i == 8 ? CollectionKind::Full : CollectionKind::Minor,
                      stats.latest->kind);
            EXPECT_EQ(i == 8, before != old.get());
            EXPECT_FALSE(vm.safepoint_requests().pending());
        }
    }

    TEST_F(VMMinorCollection, StablePressureOverridesExplicitMinor)
    {
        auto *before = old.get();
        vm.request_collection(CollectionKind::Minor);
        auto *other = vm.make_new_thread();
        vm.set_allocation_budget_for_testing(DefaultSlabSize);
        (void)other->make_internal_raw<HandleChunk>();
        ASSERT_EQ(Value::from_smi(42), context.run_file(L"42\n"));
        EXPECT_NE(before, old.get());
        EXPECT_FALSE(vm.safepoint_requests().pending());
    }

    TEST_F(VMMinorCollection, OnlyFullSweepReusesStableSlots)
    {
        // Use a separate heap so the dead chunk is the first reusable hole.
        auto *allocator = vm.make_new_thread();
        StackHeapRoot<HandleChunk> live(
            thread, allocator->make_internal_raw<HandleChunk>());
        auto *dead = allocator->make_internal_raw<HandleChunk>();
        ASSERT_TRUE(collect_minor());
        StackHeapRoot<HandleChunk> next(
            thread, allocator->make_internal_raw<HandleChunk>());
        EXPECT_NE(dead, next.get());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(dead, allocator->make_internal_raw<HandleChunk>());
    }
}  // namespace
