#include "bytecode/code_object.h"
#include "memory/native_layout_descriptor.h"
#include "memory/root.h"
#include "object_model/overflow_slots.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "runtime/expanded_call.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <vector>

using namespace cl;

namespace
{
    void expect_references(HeapObject *object,
                           const std::vector<HeapObject *> &expected)
    {
        std::vector<HeapObject *> actual;
        visit_strong_reference_slots(object, [&](HeapReferenceSlot slot) {
            actual.push_back(slot.load_pointer());
        });
        EXPECT_EQ(expected.size(), actual.size());
        for(HeapObject *reference: expected)
        {
            EXPECT_EQ(std::count(expected.begin(), expected.end(), reference),
                      std::count(actual.begin(), actual.end(), reference));
        }
    }

    template <typename Array> HeapObject *array_backing(Array &array)
    {
        HeapObject *backing = nullptr;
        size_t cells = 0;
        array.visit_strong_reference_slots([&](HeapReferenceSlot slot) {
            ++cells;
            backing = slot.load_pointer();
        });
        EXPECT_EQ(1u, cells);
        return backing;
    }
}  // namespace

TEST(StrongReferenceSlots, CodeObjectVisitsMemberCellsAndTracingCacheSlots)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    TValue<String> name(thread->make_object_value<String>(L"name"));
    TValue<String> replacement(
        thread->make_object_value<String>(L"replacement"));
    ModuleObject *module(context.make_test_module_object(
        name, context.vm().global_builtins_module().raw_value()));
    Scope *scope(thread->make_internal_raw<Scope>(thread, nullptr));
    OverflowSlots *overflow(thread->make_internal_raw<OverflowSlots>(0, 1));
    CodeObject *code(thread->make_object_raw<CodeObject>(
        nullptr, TValue<ModuleObject>::from_oop(module), scope, name));
    code->overflow_storage = overflow;
    code->lexical_qualname = Optional<TValue<String>>::some(name);
    code->docstring = Optional<TValue<String>>(name);
    code->function_keyword_remap.add(thread, code, name, 7);
    code->constant_table.reserve(12);
    code->constant_table.emplace_back(name.raw_value());
    code->constant_table.emplace_back(name.raw_value());
    code->constant_table.emplace_back(Value::from_smi(42));

    auto &caches = code->inline_caches;
    caches.function_call_caches.emplace_back();
    caches.function_call_caches.back().guard =
        CallTargetGuard::exact(name.extract());
    caches.operator_caches.emplace_back();
    caches.operator_caches.back().operand_shape_keys[0] =
        ShapeKey::from_shape(code->get_shape());
    // Include both an absent plan and an owned plan in external native storage.
    caches.expanded_call_caches.resize(2);
    auto &expanded = caches.expanded_call_caches.back();
    ValidityCell *guard_cell(thread->make_internal_raw<ValidityCell>(
        ValidityCellDependencyMutability::Mutable));
    expanded.guard = CallTargetGuard::exact(name.extract(), guard_cell);
    expanded.binding_plan = std::make_unique<ExpandedCallCachedPlan>();
    expanded.binding_plan->keyword_names.emplace_back(name);
    expanded.binding_plan->keyword_names.emplace_back(name);

    HeapObject *names_backing =
        array_backing(code->function_keyword_remap.keyword_bindable_names);
    HeapObject *indexes_backing = array_backing(
        code->function_keyword_remap.keyword_bindable_parameter_indexes);
    std::vector<HeapObject *> expected{
        code->get_shape(), overflow,        module,         scope,
        name.extract(),    name.extract(),  name.extract(), nullptr,
        names_backing,     indexes_backing, name.extract(), name.extract(),
        nullptr,           name.extract(),  name.extract()};
    expected.insert(expected.end(), {name.extract(), name.extract(), guard_cell,
                                     code->get_shape()});
    expect_references(code, expected);

    size_t rewrites = 0;
    visit_strong_reference_slots(code, [&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == name.extract())
        {
            slot.rewrite_pointer(replacement.extract());
            ++rewrites;
        }
    });
    EXPECT_EQ(9u, rewrites);
    EXPECT_EQ(replacement, code->name.value());
    EXPECT_EQ(replacement.raw_value(), code->lexical_qualname.raw_value());
    EXPECT_EQ(replacement.raw_value(), code->docstring.raw_value());
    EXPECT_EQ(replacement.raw_value(), code->constant_table[0].value());
    EXPECT_EQ(replacement.raw_value(), code->constant_table[1].value());
    EXPECT_EQ(Value::from_smi(42), code->constant_table[2].value());
    EXPECT_EQ(replacement, expanded.binding_plan->keyword_names[0].value());
    EXPECT_EQ(replacement, expanded.binding_plan->keyword_names[1].value());
    auto *guard_name = replacement.extract();
    EXPECT_EQ(guard_name, caches.function_call_caches[0].guard.identity);
    EXPECT_EQ(guard_name, expanded.guard.identity);
    EXPECT_EQ(guard_cell, expanded.guard.validity_cell);
    // Neither the module nor the VM-array backing is recursively scanned.
    EXPECT_EQ(name.raw_value(), code->function_keyword_remap.name_at(0));

    // Restore the original graph after simulated relocation.
    visit_strong_reference_slots(code, [&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == replacement.extract())
        {
            slot.rewrite_pointer(name.extract());
        }
    });
    expect_references(names_backing, {name.extract()});
    expect_references(indexes_backing, {});
}

TEST(StrongReferenceSlots, RewritesArrayBackingHandlesWithoutVisitingElements)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackHeapRoot<CodeObject> code(thread, context.compile_file(L"pass"));
    CodeObject *replacement(context.compile_file(L"pass"));
    TValue<String> name(thread->make_object_value<String>(L"first"));
    TValue<String> other(thread->make_object_value<String>(L"second"));
    auto &original_remap = code->function_keyword_remap;
    auto &new_remap = replacement->function_keyword_remap;
    original_remap.add(thread, code.get(), name, 7);
    new_remap.add(thread, replacement, other, 9);
    HeapObject *old_names =
        array_backing(original_remap.keyword_bindable_names);
    HeapObject *old_indexes =
        array_backing(original_remap.keyword_bindable_parameter_indexes);
    HeapObject *new_names = array_backing(new_remap.keyword_bindable_names);
    HeapObject *new_indexes =
        array_backing(new_remap.keyword_bindable_parameter_indexes);

    size_t rewrites = 0;
    visit_strong_reference_slots(code.get(), [&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == old_names)
        {
            slot.rewrite_pointer(new_names);
            ++rewrites;
        }
        else if(slot.load_pointer() == old_indexes)
        {
            slot.rewrite_pointer(new_indexes);
            ++rewrites;
        }
    });
    EXPECT_EQ(2u, rewrites);
    EXPECT_EQ(other.raw_value(), original_remap.name_at(0));
    EXPECT_EQ(9, original_remap.parameter_index_at(0));

    visit_strong_reference_slots(code.get(), [&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == new_names)
        {
            slot.rewrite_pointer(old_names);
        }
        else if(slot.load_pointer() == new_indexes)
        {
            slot.rewrite_pointer(old_indexes);
        }
    });
    EXPECT_EQ(name.raw_value(), original_remap.name_at(0));
    EXPECT_EQ(7, original_remap.parameter_index_at(0));
}

TEST(StrongReferenceSlots, ShapeIncludesLatentNamesAndTransitions)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    TValue<String> name(thread->make_object_value<String>(L"a"));
    TValue<String> replacement(thread->make_object_value<String>(L"b"));
    auto cls_name = context.vm().get_or_create_interned_string_value(L"Slots");
    ClassObject *cls(thread->make_internal_raw<ClassObject>(
        thread, cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance));
    Shape *root(Shape::make_root_with_single_descriptor(
        TValue<ClassObject>::from_oop(cls), name,
        DescriptorInfo::make({0, StorageKind::Inline},
                             descriptor_flag(DescriptorFlag::StableSlot)),
        1, 2, shape_flag(ShapeFlag::None)));
    Shape *latent =
        root->derive_transition(thread, name, ShapeTransitionVerb::Delete);
    Shape *successor =
        latent->derive_transition(thread, name, ShapeTransitionVerb::Add);
    Shape *new_successor(successor->clone_with_flags(successor->flags()));
    ASSERT_EQ(1u, latent->latent_count());
    expect_references(latent, {cls, name.extract(), name.extract(), successor});

    size_t rewrites = 0;
    visit_strong_reference_slots(latent, [&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == name.extract())
        {
            slot.rewrite_pointer(replacement.extract());
            ++rewrites;
        }
        else if(slot.load_pointer() == successor)
        {
            slot.rewrite_pointer(new_successor);
            ++rewrites;
        }
    });
    EXPECT_EQ(3u, rewrites);
    EXPECT_EQ(replacement, latent->get_property_name(0));
    EXPECT_EQ(new_successor,
              latent->lookup_transition(replacement, ShapeTransitionVerb::Add,
                                        descriptor_flag(DescriptorFlag::None)));
    EXPECT_EQ(name, root->get_property_name(0));
    EXPECT_EQ(name, successor->get_property_name(0));

    visit_strong_reference_slots(latent, [&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == replacement.extract())
        {
            slot.rewrite_pointer(name.extract());
        }
        else if(slot.load_pointer() == new_successor)
        {
            slot.rewrite_pointer(successor);
        }
    });
}

TEST(StrongReferenceSlots, InverseDeleteTargetIsWritable)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto name = context.vm().get_or_create_interned_string_value(L"x");
    auto cls_name =
        context.vm().get_or_create_interned_string_value(L"Inverse");
    auto *cls = thread->make_internal_raw<ClassObject>(
        thread, cls_name, 1, context.vm().object_class(),
        NativeLayoutId::Instance);
    Shape *root = cls->get_instance_root_shape();
    Shape *child =
        root->derive_transition(thread, name, ShapeTransitionVerb::Add);
    Shape *replacement = root->clone_with_flags(root->flags());
    ASSERT_EQ(root,
              child->lookup_transition(name, ShapeTransitionVerb::Delete));
    visit_strong_reference_slots(child, [&](HeapReferenceSlot slot) {
        if(slot.load_pointer() == root)
            slot.rewrite_pointer(replacement);
    });
    EXPECT_EQ(replacement,
              child->lookup_transition(name, ShapeTransitionVerb::Delete));
}
