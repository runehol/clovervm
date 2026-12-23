#include "builtin_types/slice.h"
#include "builtin_types/module_object.h"
#include "builtin_types/string_builder.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/shape.h"
#include "object_model/typed_value.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <cassert>
#include <cstddef>

namespace cl
{
    Slice::Slice(Shape *initial_shape, Value first, Value last, Value stride)
        : InlineSlotObject(initial_shape, native_layout,
                           inline_slots_by_derived_constructor),
          start(first), stop(last), step(stride)
    {
        assert(initial_shape->get_next_slot_index() ==
               static_cast<int32_t>(kInlineSlotCount));
    }

    static constexpr DescriptorFlags slice_slot_flags()
    {
        return descriptor_flag(DescriptorFlag::StableSlot) |
               descriptor_flag(DescriptorFlag::ReadOnly);
    }

    static ShapeRootDescriptor make_slice_slot_descriptor(VirtualMachine *vm,
                                                          const wchar_t *name,
                                                          uint32_t slot_index)
    {
        return ShapeRootDescriptor{
            vm->get_or_create_interned_string_value(name),
            DescriptorInfo::make(
                StorageLocation{int32_t(slot_index), StorageKind::Inline},
                slice_slot_flags())};
    }

    static void install_slice_instance_shapes(VirtualMachine *vm,
                                              ClassObject *cls)
    {
        ShapeRootDescriptor descriptors[] = {
            make_slice_slot_descriptor(vm, L"start", Slice::kStartSlot),
            make_slice_slot_descriptor(vm, L"stop", Slice::kStopSlot),
            make_slice_slot_descriptor(vm, L"step", Slice::kStepSlot),
        };

        BuiltinInstanceShapeBuilder(vm, cls, BuiltinInstanceShapeDefaults::None,
                                    Slice::kInlineSlotCount)
            .add_slot(descriptors[0].name, Slice::kStartSlot,
                      slice_slot_flags())
            .add_slot(descriptors[1].name, Slice::kStopSlot, slice_slot_flags())
            .add_slot(descriptors[2].name, Slice::kStepSlot, slice_slot_flags())
            .install(immutable_shape_flags());
        Shape *general_shape = cls->get_instance_root_shape();
        Shape *step_none_shape = Shape::make_immortal_root_with_descriptors(
            vm, TValue<ClassObject>::from_oop(cls), descriptors,
            std::size(descriptors), general_shape->get_next_slot_index(),
            general_shape->present_count(),
            general_shape->get_inline_slot_capacity(), immutable_shape_flags());
        vm->install_slice_shapes(cls, step_none_shape, general_shape);
    }

    TValue<Slice> make_slice(ThreadState *thread, Value start, Value stop,
                             Value step)
    {
        VirtualMachine *vm = thread->get_machine();
        Shape *initial_shape = step.is_none() ? vm->slice_step_none_shape()
                                              : vm->slice_general_shape();
        return thread->make_object_value_with_initial_shape<Slice>(
            initial_shape, start, stop, step);
    }

    static Value native_slice_new(ThreadState *thread, Value cls_value,
                                  Value args_value)
    {
        VirtualMachine *vm = thread->get_machine();
        if(cls_value != Value::from_oop(vm->slice_class()))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"slice.__new__ expects slice as cls");
        }
        TValue<Tuple> args = CL_TRY(TValue<Tuple>::from_value_or_raise(
            thread, args_value, L"TypeError",
            L"slice.__new__ expects argument tuple"));
        switch(args.extract()->size())
        {
            case 1:
                return make_slice(thread, Value::None(),
                                  args.extract()->item_unchecked(0),
                                  Value::None())
                    .raw_value();
            case 2:
                return make_slice(thread, args.extract()->item_unchecked(0),
                                  args.extract()->item_unchecked(1),
                                  Value::None())
                    .raw_value();
            case 3:
                return make_slice(thread, args.extract()->item_unchecked(0),
                                  args.extract()->item_unchecked(1),
                                  args.extract()->item_unchecked(2))
                    .raw_value();
            default:
                return thread->set_pending_builtin_exception_string(
                    L"TypeError",
                    args.extract()->size() == 0
                        ? L"slice expected at least 1 argument, got 0"
                        : L"slice expected at most 3 arguments");
        }
    }

    static Value native_slice_repr(ThreadState *thread, Value self)
    {
        StackRoot<TValue<Slice>> slice(
            thread, CL_TRY(TValue<Slice>::from_value_or_raise(
                        thread, self, L"TypeError",
                        L"slice.__repr__ expects a slice receiver")));
        StringBuilder builder;
        builder.append_c_str(L"slice(");
        CL_PROPAGATE_EXCEPTION(
            builder.append_repr(thread, slice.extract()->start));
        builder.append_c_str(L", ");
        CL_PROPAGATE_EXCEPTION(
            builder.append_repr(thread, slice.extract()->stop));
        builder.append_c_str(L", ");
        CL_PROPAGATE_EXCEPTION(
            builder.append_repr(thread, slice.extract()->step));
        builder.append_char(L')');
        return builder.finish(thread);
    }

    static Value native_slice_indices(ThreadState *thread, Value self,
                                      Value length_value)
    {
        TValue<Slice> slice = CL_TRY(TValue<Slice>::from_value_or_raise(
            thread, self, L"TypeError",
            L"slice.indices expects a slice receiver"));
        int64_t sequence_length =
            CL_TRY(slice_field_to_smi(thread, length_value));
        if(sequence_length < 0)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"length should not be negative");
        }
        NormalizedGeneralSlice normalized = CL_TRY(
            normalize_general_slice_for_length(thread, slice, sequence_length));

        TValue<Tuple> result = thread->make_object_value<Tuple>(3);
        result.extract()->initialize_item_unchecked(
            thread, 0, Value::from_smi(normalized.start));
        result.extract()->initialize_item_unchecked(
            thread, 1, Value::from_smi(normalized.stop));
        result.extract()->initialize_item_unchecked(
            thread, 2, Value::from_smi(normalized.step));
        return result.raw_value();
    }

    BuiltinClassDefinition make_slice_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::Slice};
        ClassObject *cls = ClassObject::make_builtin_class<Slice>(
            vm, vm->get_or_create_interned_string_value(L"slice"),
            Slice::kInlineSlotCount, nullptr, 0, vm->object_class(),
            SubclassPolicy::Disallowed, immutable_shape_flags());
        install_slice_instance_shapes(vm, cls);
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    void install_slice_class_methods(VirtualMachine *vm)
    {
        BuiltinIntrinsicMethod methods[] = {
            with_varargs(builtin_intrinsic_method(L"__new__", native_slice_new,
                                                  L"Create a slice object.")),
            builtin_intrinsic_method(L"__repr__", native_slice_repr,
                                     L"Return repr(self)."),
            builtin_intrinsic_method(L"indices", native_slice_indices,
                                     L"Return normalized slice indices."),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->slice_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");
    }

    void install_slice_python_methods(VirtualMachine *vm,
                                      ModuleObject *implementation_module)
    {
        const wchar_t *method_names[] = {L"__eq__", L"__ne__", L"__lt__",
                                         L"__le__", L"__gt__", L"__ge__"};
        const wchar_t *helper_names[] = {
            L"_clover_slice_eq", L"_clover_slice_ne", L"_clover_slice_lt",
            L"_clover_slice_le", L"_clover_slice_gt", L"_clover_slice_ge"};
        DescriptorFlags flags = descriptor_flag(DescriptorFlag::ReadOnly) |
                                descriptor_flag(DescriptorFlag::StableSlot);
        for(size_t idx = 0; idx < std::size(method_names); ++idx)
        {
            Value function = implementation_module->get_own_property(
                vm->get_or_create_interned_string_value(helper_names[idx]));
            if(!has_native_layout<Function>(function))
            {
                fatal("trusted builtin_implementations.py did not define slice "
                      "method");
            }
            bool stored = vm->slice_class()->define_own_property(
                vm->get_default_thread(),
                vm->get_or_create_interned_string_value(method_names[idx]),
                function, flags);
            assert(stored);
            (void)stored;
        }
    }

}  // namespace cl
