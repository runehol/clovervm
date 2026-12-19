#ifndef CL_WEAK_REFERENCE_H
#define CL_WEAK_REFERENCE_H

#include "object_model/builtin_class_registry.h"
#include "object_model/instance.h"
#include <cstdint>

namespace cl
{
    class ModuleObject;

    class WeakReference final : public Object
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::WeakReference;
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;

        WeakReference(ClassObject *cls, Instance *target)
            : Object(cls, native_layout), target_(target)
        {
            assert(target != nullptr);
        }

        Value dereference() const
        {
            return target_ ? Value::from_oop(target_) : Value::None();
        }

        [[nodiscard]] static Value hash(ThreadState *thread, Value self);
        static void visit_weak_reference_units(HeapObject *, WeakUnitVisitor);

        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(WeakReference, Object, 0);
        CL_DECLARE_STATIC_OBJECT_SIZE(WeakReference);
        CL_DECLARE_VISIT_WEAK_UNITS(WeakReference, visit_weak_reference_units);

    private:
        // Non-owning. Only weak repair may rewrite or clear it after creation.
        Instance *target_;
        int64_t cached_hash_ = 0;
        bool has_cached_hash_ = false;
    };

    BuiltinClassDefinition make_weak_reference_class(VirtualMachine *vm);
    void install_weak_reference_methods(VirtualMachine *vm,
                                        ModuleObject *module);
}  // namespace cl
#endif
