#include "builtin_types/module_loader_object.h"

#include "builtin_types/str.h"
#include "object_model/attribute_descriptor.h"
#include "object_model/class_object.h"
#include "object_model/shape.h"
#include "runtime/runtime_helpers.h"
#include "runtime/virtual_machine.h"
#include <iterator>

namespace cl
{
    ModuleLoaderObject::ModuleLoaderObject(ClassObject *cls, Value _kind,
                                           Value _name, Value _path)
        : InlineSlotObject(cls, native_layout), kind(_kind), name(_name),
          path(_path)
    {
    }

    static void install_module_loader_instance_root_shape(VirtualMachine *vm,
                                                          ClassObject *cls)
    {
        BuiltinInstanceShapeBuilder(
            vm, cls, BuiltinInstanceShapeDefaults::DunderClassAndDict,
            ModuleLoaderObject::kInlineSlotCount)
            .add_slot(L"kind", ModuleLoaderObject::kKindSlot)
            .add_slot(L"name", ModuleLoaderObject::kNameSlot)
            .add_slot(L"path", ModuleLoaderObject::kPathSlot)
            .install(shape_flag(ShapeFlag::DisallowAttributeAddDelete));
    }

    BuiltinClassDefinition make_module_loader_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::ModuleLoaderObject};
        ClassObject *cls = ClassObject::make_builtin_class<ModuleLoaderObject>(
            vm, vm->get_or_create_interned_string_value(L"module_loader"),
            ModuleLoaderObject::kInlineSlotCount, nullptr, 0,
            vm->object_class(), SubclassPolicy::Disallowed);
        install_module_loader_instance_root_shape(vm, cls);
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Internal);
    }

}  // namespace cl
