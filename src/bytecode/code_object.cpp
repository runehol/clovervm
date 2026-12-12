#include "bytecode/code_object.h"
#include "bytecode/inline_cache_slots.h"
#include "jit/jit_code_object.h"
#include "memory/gc_config.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/refcount.h"
#include "object_model/shape.h"
#include "runtime/expanded_call.h"
#include "runtime/virtual_machine.h"

#include <cassert>
#include <type_traits>
#include <vector>

namespace cl
{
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
        mode = other.mode;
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

    namespace
    {
        template <typename T>
        gc::WeakState repair_weak_target(T *&target, WeakResolver resolver)
        {
            if(target == nullptr)
            {
                return gc::WeakState::Resolved;
            }
            WeakResolution resolution =
                resolver(const_cast<std::remove_const_t<T> *>(target));
            if(resolution.state == gc::WeakState::Resolved)
            {
                HeapReferenceSlot(&target).rewrite_pointer(resolution.target);
            }
            return resolution.state;
        }

        gc::WeakState repair_weak_value(Value &value, WeakResolver resolver)
        {
            if(!value.is_ptr())
            {
                return gc::WeakState::Resolved;
            }
            WeakResolution resolution = resolver(value.as.ptr);
            if(resolution.state == gc::WeakState::Resolved)
            {
                HeapReferenceSlot(&value).rewrite_pointer(resolution.target);
            }
            return resolution.state;
        }

        // Accumulate without short-circuiting: Pending must not prevent other
        // fields from being repaired. Dead dominates Pending for whole-entry
        // invalidation, but no field is dereferenced through its weak target.
        class WeakCacheRepair
        {
        public:
            explicit WeakCacheRepair(WeakResolver resolver)
                : resolver_(resolver)
            {
            }

            template <typename T> void target(T *&value)
            {
                observe(repair_weak_target(value, resolver_));
            }

            void value(Value &value)
            {
                observe(repair_weak_value(value, resolver_));
            }
            void key(ShapeKey &key)
            {
                observe(key.repair_weak_reference(resolver_));
            }
            gc::WeakState state() const { return state_; }

        private:
            void observe(gc::WeakState state)
            {
                if(state == gc::WeakState::Dead ||
                   state_ == gc::WeakState::Resolved)
                {
                    state_ = state;
                }
            }

            WeakResolver resolver_;
            gc::WeakState state_ = gc::WeakState::Resolved;
        };

        template <typename Cache>
        gc::WeakRepairResult repair_cache_unit(Cache &cache,
                                               WeakResolver resolver)
        {
            WeakCacheRepair repair(resolver);
            inline_cache_detail::visit_fields(cache, repair);
            switch(repair.state())
            {
                case gc::WeakState::Dead:
                    // No mutator or observer runs during repair. Any partial
                    // repairs are discarded together with the whole entry.
                    // Expanded-call reset releases its owned name plan; weak
                    // pointer repair itself performs no refcount operations.
                    cache = Cache{};
                    return gc::WeakRepairResult::Complete;
                case gc::WeakState::Pending:
                    return gc::WeakRepairResult::Pending;
                case gc::WeakState::Resolved:
                    return gc::WeakRepairResult::Complete;
            }
            __builtin_unreachable();
        }

    }  // namespace

    void CodeObject::visit_weak_reference_units(HeapObject *obj,
                                                WeakUnitVisitor visitor)
    {
        assert(obj->native_layout_id() == native_layout);
        if constexpr(UseTracingGC)
            return;

        auto &caches = static_cast<CodeObject *>(obj)->inline_caches;
        inline_cache_detail::visit_entries(
            caches, [&]<typename Cache>(Cache &cache) {
                visitor(WeakRepairUnit::bind<repair_cache_unit<Cache>>(cache));
            });
    }

    void CodeObject::release_managed_references(HeapObject *obj)
    {
        assert(obj->native_layout_id() == native_layout);
        CodeObject *code_object = static_cast<CodeObject *>(obj);

        decref_heap_ptr(code_object->shape);
        code_object->shape = nullptr;
        code_object->overflow_storage.release_ref();

        code_object->defining_module.release_ref();
        code_object->local_scope.release_ref();
        code_object->name.release_ref();
        code_object->lexical_qualname.release_ref();
        code_object->docstring.release_ref();
        code_object->function_keyword_remap.release_refs();
        code_object->jit_code.release_ref();

        code_object->inline_caches.clear();
        code_object->constant_table.clear();
    }

    void CodeObject::destroy(HeapObject *obj)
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
    }

    BuiltinClassDefinition make_code_object_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::CodeObject};
        ClassObject *cls = ClassObject::make_builtin_class<CodeObject>(
            vm->get_or_create_interned_string_value(L"code"), 0, nullptr, 0,
            vm->object_class(), SubclassPolicy::Disallowed,
            immutable_shape_flags());
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Internal);
    }
}  // namespace cl
