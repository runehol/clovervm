#ifndef CL_MODULE_OBJECT_H
#define CL_MODULE_OBJECT_H

#include "object_model/builtin_class_registry.h"
#include "object_model/heap_ptr.h"
#include "object_model/member.h"
#include "object_model/object.h"
#include "object_model/typed_value.h"
#include "object_model/validity_cell.h"
#include "object_model/value.h"
#include "object_model/weak_validity_cell_array.h"
#include <cstdint>
#include <type_traits>

namespace cl
{
    class ClassObject;
    class ThreadState;
    class VirtualMachine;
    class ModuleObject;
    class String;
    class VirtualMachine;

    class ModuleBuiltinsLookup
    {
    public:
        Value builtins_object;
        ModuleObject *builtins_module;
        ValidityCell *lookup_validity_cell;

        static ModuleBuiltinsLookup module(ModuleObject *builtins_module,
                                           ValidityCell *lookup_validity_cell);

        static ModuleBuiltinsLookup uncacheable(Value builtins_object);

        bool is_module() const { return builtins_module != nullptr; }
    };

    class ModuleObject : public InlineSlotObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::ModuleObject;
        static constexpr uint32_t module_predefined_slot_name = 0;
        static constexpr uint32_t module_predefined_slot_builtins = 1;
        static constexpr uint32_t module_predefined_slot_count = 2;
        static constexpr uint32_t kPredefinedInlineSlotCount =
            module_predefined_slot_count;
        static constexpr uint32_t module_inline_storage_slot_count = 256;

        ModuleObject(ClassObject *cls, ThreadState *thread, TValue<String> name,
                     Value builtins, Value doc, Value package, Value loader,
                     Value spec, Value file);

        Value get_name_binding() const { return name_binding.value(); }
        void set_name_binding(ThreadState *thread, Value value);
        Value get_builtins_binding() const { return builtins_binding.value(); }
        void set_builtins_binding(ThreadState *thread, Value value);
        void delete_builtins_binding(ThreadState *thread);
        ValidityCell *current_module_globals_validity_cell() const
        {
            return module_globals_validity_cell.extract();
        }
        ValidityCell *current_module_builtins_validity_cell() const
        {
            return module_builtins_validity_cell.extract();
        }
        ALWAYSINLINE ValidityCell *
        get_or_create_module_globals_validity_cell(ThreadState *thread)
        {
            ValidityCell *cell = module_globals_validity_cell.extract();
            if(likely(cell != nullptr && cell->is_valid()))
            {
                return cell;
            }
            return create_module_globals_validity_cell_slow(thread);
        }
        ModuleBuiltinsLookup get_module_builtins_lookup(ThreadState *thread);
        uint32_t attached_dependent_lookup_validity_cell_count() const
        {
            return attached_dependent_lookup_validity_cells.size();
        }
        void attach_dependent_lookup_validity_cell(ThreadState *thread,
                                                   ValidityCell *cell);
        void invalidate_module_builtins_binding_validity_cell();
        void invalidate_module_lookup_validity_cells();

    private:
        static constexpr uint32_t module_extra_inline_attribute_slot_count =
            module_inline_storage_slot_count - module_predefined_slot_count;

        NOINLINE ValidityCell *
        create_module_globals_validity_cell_slow(ThreadState *thread);
        NOINLINE ValidityCell *create_module_builtins_validity_cell_slow(
            ThreadState *thread, ModuleObject *builtins_module);

        Member<Value> name_binding;
        Member<Value> builtins_binding;
        Value module_extra_inline_attribute_slots
            [module_extra_inline_attribute_slot_count];
        MemberHeapPtr<ValidityCell> module_globals_validity_cell;
        MemberHeapPtr<ValidityCell> module_builtins_validity_cell;
        WeakValidityCellArray attached_dependent_lookup_validity_cells;

    public:
        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(
            ModuleObject, InlineSlotObject,
            module_inline_storage_slot_count + 2 +
                WeakValidityCellArray::embedded_value_count);
        CL_DECLARE_STATIC_OBJECT_SIZE(ModuleObject);
    };

    static_assert(std::is_trivially_destructible_v<ModuleObject>);

    BuiltinClassDefinition make_module_class(VirtualMachine *vm);
    void install_module_class_methods(VirtualMachine *vm);

}  // namespace cl

#endif  // CL_MODULE_OBJECT_H
