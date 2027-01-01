#include "bytecode/code_object.h"
#include "gc/write_barrier.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/jit_code_object.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/shape.h"
#include "runtime/expanded_call.h"
#include "runtime/virtual_machine.h"

#include <cassert>
#include <vector>

namespace cl
{
    void AttributeReadInlineCache::populate(
        ThreadState *thread, CodeObject *owner, Value receiver,
        const AttributeReadDescriptor &descriptor)
    {
        assert(receiver.is_ptr());
        assert(descriptor.is_cacheable());
        ensure_write_barrier(thread, owner);
        receiver_shape = receiver.get_ptr<Object>()->get_shape();
        lookup_validity_cell = descriptor.lookup_validity_cell;
        plan = descriptor.plan;
    }

    void AttributeMutationInlineCache::populate(
        ThreadState *thread, CodeObject *owner, Value receiver,
        const AttributeWriteDescriptor &descriptor)
    {
        assert(receiver.is_ptr());
        assert(descriptor.is_cacheable());
        ensure_write_barrier(thread, owner);
        receiver_shape = receiver.get_ptr<Object>()->get_shape();
        lookup_validity_cell = descriptor.lookup_validity_cell;
        plan = descriptor.plan;
    }

    void AttributeMutationInlineCache::populate(
        ThreadState *thread, CodeObject *owner, Value receiver,
        const AttributeDeleteDescriptor &descriptor)
    {
        assert(receiver.is_ptr());
        assert(descriptor.is_cacheable());
        ensure_write_barrier(thread, owner);
        receiver_shape = receiver.get_ptr<Object>()->get_shape();
        lookup_validity_cell = descriptor.lookup_validity_cell;
        plan = descriptor.plan;
    }

    void AttributeMutationInlineCache::populate(
        ThreadState *thread, CodeObject *owner, Value receiver,
        AttributeMutationPlan mutation_plan, ValidityCell *validity_cell)
    {
        assert(receiver.is_ptr());
        assert(validity_cell != nullptr);
        ensure_write_barrier(thread, owner);
        receiver_shape = receiver.get_ptr<Object>()->get_shape();
        lookup_validity_cell = validity_cell;
        plan = mutation_plan;
    }

    void ModuleGlobalReadInlineCache::populate(
        ThreadState *thread, CodeObject *owner,
        const ModuleGlobalReadDescriptor &descriptor)
    {
        assert(descriptor.is_cacheable());
        assert(descriptor.plan.kind == ModuleGlobalReadPlanKind::Slot);
        ensure_write_barrier(thread, owner);
        lookup_validity_cell = descriptor.lookup_validity_cell;
        slot = descriptor.plan.slot_plan;
    }

    void ModuleGlobalMutationInlineCache::populate(
        ThreadState *thread, CodeObject *owner,
        const ModuleGlobalWriteDescriptor &descriptor)
    {
        assert(descriptor.is_cacheable());
        assert(descriptor.plan.kind ==
               ModuleGlobalMutationPlanKind::StoreExisting);
        ensure_write_barrier(thread, owner);
        lookup_validity_cell = descriptor.lookup_validity_cell;
        store_existing = descriptor.plan.store_existing_plan;
    }

    ExpandedCallInlineCache::ExpandedCallInlineCache() = default;
    ExpandedCallInlineCache::~ExpandedCallInlineCache() = default;
    ExpandedCallInlineCache::ExpandedCallInlineCache(
        ExpandedCallInlineCache &&) noexcept = default;
    ExpandedCallInlineCache &ExpandedCallInlineCache::operator=(
        ExpandedCallInlineCache &&) noexcept = default;

    ExpandedCallInlineCache::ExpandedCallInlineCache(
        const ExpandedCallInlineCache &other)
    {
        *this = other;
    }

    ExpandedCallInlineCache &
    ExpandedCallInlineCache::operator=(const ExpandedCallInlineCache &other)
    {
        if(this == &other)
        {
            return *this;
        }
        auto cloned_plan =
            other.binding_plan != nullptr
                ? std::make_unique<ExpandedCallCachedPlan>(*other.binding_plan)
                : nullptr;
        guard = other.guard;
        function = other.function;
        receiver_binding = other.receiver_binding;
        has_method_receiver = other.has_method_receiver;
        adaptation_entry = other.adaptation_entry;
        binding_plan = std::move(cloned_plan);
        return *this;
    }

    void InlineCacheTables::clear()
    {
        for(AttributeReadInlineCache &cache: attribute_read_caches)
        {
            cache.clear();
        }
        for(AttributeMutationInlineCache &cache: attribute_mutation_caches)
        {
            cache.clear();
        }
        for(ModuleGlobalReadInlineCache &cache: module_global_read_caches)
        {
            cache.clear();
        }
        for(ModuleGlobalMutationInlineCache &cache:
            module_global_mutation_caches)
        {
            cache.clear();
        }
        for(FunctionCallInlineCache &cache: function_call_caches)
        {
            cache = FunctionCallInlineCache{};
        }
        for(KeywordCallInlineCache &cache: keyword_call_caches)
        {
            cache = KeywordCallInlineCache{};
        }
        for(ExpandedCallInlineCache &cache: expanded_call_caches)
        {
            cache = ExpandedCallInlineCache{};
        }
        for(OperatorInlineCache &cache: operator_caches)
        {
            cache.clear();
        }
    }

    void CodeObject::destroy(VirtualMachine *, HeapObject *obj)
    {
        assert(obj->native_layout_id() == native_layout);
        CodeObject *code_object = static_cast<CodeObject *>(obj);
        code_object->~CodeObject();
    }

    void CodeObject::publish_jit_code(jit::JitCodeObject *object)
    {
        assert(object != nullptr);
        assert(jit_code == nullptr);
        jit_code = object;
#if defined(__aarch64__)
        if(function_signature.n_parameters <= jit::MaxRegisterEntryParameters)
        {
            jit_call_entry = object->entry();
            interpreter_call_entry = reinterpret_cast<InterpreterEntry>(
                object->interpreter_tail_entry_thunk().bits());
        }
#endif
    }

    BuiltinClassDefinition make_code_object_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::CodeObject};
        ClassObject *cls = ClassObject::make_builtin_class<CodeObject>(
            vm, vm->get_or_create_interned_string_value(L"code"), 0, nullptr, 0,
            vm->object_class(), SubclassPolicy::Disallowed,
            immutable_shape_flags());
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Internal);
    }
}  // namespace cl
