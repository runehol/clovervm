#ifndef CL_CLASS_OBJECT_H
#define CL_CLASS_OBJECT_H

#include "memory/heap_construction.h"
#include "object_model/attribute_descriptor.h"
#include "object_model/builtin_class_registry.h"
#include "object_model/heap_ptr.h"
#include "object_model/instance.h"
#include "object_model/member.h"
#include "object_model/object.h"
#include "object_model/shape.h"
#include "object_model/typed_value.h"
#include "object_model/validity_cell.h"
#include "object_model/value.h"
#include "object_model/weak_validity_cell_array.h"
#include <cstdint>
#include <optional>
#include <vector>

namespace cl
{
    class ClassObject;
    class Function;
    class ThreadState;
    class Tuple;
    class VirtualMachine;

    struct BuiltinClassMethod
    {
        TValue<String> name;
        Value value;
    };

    enum class BuiltinInstanceShapeDefaults
    {
        None,
        DunderClass,
        DunderClassAndDict,
    };

    class BuiltinInstanceShapeBuilder
    {
    public:
        BuiltinInstanceShapeBuilder(VirtualMachine *vm, ClassObject *cls,
                                    BuiltinInstanceShapeDefaults defaults,
                                    uint32_t predefined_slot_count);

        BuiltinInstanceShapeBuilder &add_slot(const wchar_t *name,
                                              uint32_t slot_index);
        BuiltinInstanceShapeBuilder &add_slot(TValue<String> name,
                                              uint32_t slot_index);
        BuiltinInstanceShapeBuilder &add_slot(TValue<String> name,
                                              uint32_t slot_index,
                                              DescriptorFlags flags);
        BuiltinInstanceShapeBuilder &reserve_slot(uint32_t slot_index);
        BuiltinInstanceShapeBuilder &add_descriptor(TValue<String> name,
                                                    DescriptorInfo info);

        // The final latent_count descriptors reserve slots without exposing
        // instance attributes. Their native members must start not_present.
        void install(ShapeFlags shape_flags, uint32_t latent_count = 0);

    private:
        VirtualMachine *const vm;
        ClassObject *cls;
        uint32_t predefined_slot_count;
        std::vector<ShapeRootDescriptor> descriptors;
        std::vector<bool> declared_slots;
        uint32_t declared_slot_count;
        uint64_t declared_slot_index_sum;
    };

    class DescriptorProtocol
    {
    public:
        static DescriptorProtocol classify(ThreadState *thread,
                                           ClassObject *type);

        bool is_descriptor() const { return flags_ != 0; }
        bool is_data_descriptor() const { return flags_ & HasSetOrDelete; }
        bool is_non_data_descriptor() const { return flags_ == HasGet; }
        bool has_get() const { return flags_ & HasGet; }

    private:
        static constexpr uint8_t HasGet = 1 << 0;
        static constexpr uint8_t HasSetOrDelete = 1 << 1;

        explicit DescriptorProtocol(uint8_t flags) : flags_(flags) {}

        uint8_t flags_;
    };

    struct ConstructorThunkLookup
    {
        Function *thunk;
        ValidityCell *lookup_cell;

        bool is_found() const { return thunk != nullptr; }
    };

    enum class SubclassPolicy : uint8_t
    {
        Disallowed = 0,
        Allowed,
    };

    struct InstanceStorageSelection
    {
        // Borrowed from the input MRO; the caller keeps its classes alive.
        ClassObject *builtin_provider;
        NativeLayoutId layout;
        uint32_t inline_slot_capacity;
    };

    // mro is the candidate class's completed C3 MRO. Entry zero is the
    // candidate itself, whose instance storage has not yet been selected.
    [[nodiscard]] Expected<InstanceStorageSelection>
    select_instance_storage(ThreadState *thread, TValue<Tuple> mro,
                            uint32_t ordinary_instance_capacity);

    class ClassObject : public InlineSlotObject
    {
    public:
        friend class BuiltinInstanceShapeBuilder;

        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::ClassObject;
        static constexpr uint32_t class_metadata_slot_name = 0;
        static constexpr uint32_t class_metadata_slot_bases = 1;
        static constexpr uint32_t class_metadata_slot_mro = 2;
        static constexpr uint32_t class_metadata_slot_count = 3;
        static constexpr uint32_t class_predefined_slot_new = 3;
        static constexpr uint32_t class_predefined_slot_init = 4;
        static constexpr uint32_t class_predefined_slot_count = 5;
        static constexpr uint32_t kPredefinedInlineSlotCount =
            class_predefined_slot_count;
        static constexpr uint32_t class_predefined_descriptor_count = 7;
        static constexpr uint32_t class_inline_storage_slot_count = 48;

        ClassObject(
            ThreadState *thread, BootstrapObjectTag, TValue<String> name,
            uint32_t instance_inline_slot_count, ClassObject *single_base,
            NativeLayoutId instance_native_layout_id,
            ShapeFlags class_shape_flags = shape_flag(ShapeFlag::IsClassObject),
            ShapeFlags instance_shape_flags = mutable_attribute_shape_flags());

        ClassObject(
            ThreadState *thread, ClassObject *metaclass, TValue<String> name,
            uint32_t instance_inline_slot_count, ClassObject *single_base,
            NativeLayoutId instance_native_layout_id,
            ShapeFlags class_shape_flags = shape_flag(ShapeFlag::IsClassObject),
            ShapeFlags instance_shape_flags = mutable_attribute_shape_flags());

        ClassObject(
            ThreadState *thread, TValue<String> name,
            uint32_t instance_inline_slot_count, ClassObject *single_base,
            NativeLayoutId instance_native_layout_id,
            ShapeFlags class_shape_flags = shape_flag(ShapeFlag::IsClassObject),
            ShapeFlags instance_shape_flags = mutable_attribute_shape_flags());

        static Expected<TValue<ClassObject>> make(
            ThreadState *thread, ClassObject *metaclass, TValue<String> name,
            uint32_t instance_inline_slot_count, TValue<Tuple> bases,
            ShapeFlags class_shape_flags = shape_flag(ShapeFlag::IsClassObject),
            ShapeFlags instance_shape_flags = mutable_attribute_shape_flags());

        template <typename T>
        static ClassObject *make_bootstrap_builtin_class(
            VirtualMachine *vm, TValue<String> name,
            uint32_t instance_inline_slot_count,
            const BuiltinClassMethod *methods, uint32_t method_count,
            SubclassPolicy subclass_policy,
            ShapeFlags instance_shape_flags = fixed_attribute_shape_flags())
        {
            static_assert(HasNativeLayoutId<T>::value);
            return make_bootstrap_builtin_class(
                vm, name, instance_inline_slot_count, methods, method_count,
                T::native_layout, subclass_policy, instance_shape_flags);
        }

        static ClassObject *make_builtin_class(
            VirtualMachine *vm, TValue<String> name,
            uint32_t instance_inline_slot_count,
            const BuiltinClassMethod *methods, uint32_t method_count,
            ClassObject *single_base, NativeLayoutId instance_native_layout_id,
            SubclassPolicy subclass_policy,
            ShapeFlags instance_shape_flags = fixed_attribute_shape_flags());
        template <typename T>
        static ClassObject *make_builtin_class(
            VirtualMachine *vm, TValue<String> name,
            uint32_t instance_inline_slot_count,
            const BuiltinClassMethod *methods, uint32_t method_count,
            ClassObject *single_base, SubclassPolicy subclass_policy,
            ShapeFlags instance_shape_flags = fixed_attribute_shape_flags())
        {
            static_assert(HasNativeLayoutId<T>::value);
            return make_builtin_class(vm, name, instance_inline_slot_count,
                                      methods, method_count, single_base,
                                      T::native_layout, subclass_policy,
                                      instance_shape_flags);
        }

        TValue<String> get_name() const { return name.value(); }
        Value get_mro_value() const { return mro; }
        uint32_t get_instance_inline_slot_capacity() const
        {
            return instance_inline_slot_count;
        }
        NativeLayoutId instance_native_layout_id() const
        {
            return instance_native_layout_id_;
        }
        bool allows_subclasses() const
        {
            return subclass_policy_ != SubclassPolicy::Disallowed;
        }
        void freeze(ThreadState *thread);
        static void validate_inline_slot_layout();
        void install_bootstrap_inheritance(ThreadState *thread,
                                           Value bases_tuple, Value mro_tuple);
        Shape *get_instance_root_shape() const
        {
            return instance_root_shape.extract();
        }
        ValidityCell *current_mro_shape_and_contents_validity_cell() const
        {
            return mro_shape_and_contents_validity_cell.extract();
        }
        ValidityCell *
        current_mro_and_metaclass_mro_shape_and_contents_validity_cell() const
        {
            return mro_and_metaclass_mro_shape_and_contents_validity_cell
                .extract();
        }
        uint32_t attached_mro_shape_and_contents_validity_cell_count() const
        {
            return attached_mro_shape_and_contents_validity_cells.size();
        }
        ALWAYSINLINE ValidityCell *
        get_or_create_mro_shape_and_contents_validity_cell(ThreadState *thread)
        {
            ValidityCell *cell = mro_shape_and_contents_validity_cell.extract();
            if(likely(cell != nullptr && cell->is_valid()))
            {
                return cell;
            }
            return create_mro_shape_and_contents_validity_cell_slow(thread);
        }
        ALWAYSINLINE ValidityCell *
        get_or_create_mro_and_metaclass_mro_shape_and_contents_validity_cell(
            ThreadState *thread)
        {
            ValidityCell *cell =
                mro_and_metaclass_mro_shape_and_contents_validity_cell
                    .extract();
            if(likely(cell != nullptr && cell->is_valid()))
            {
                return cell;
            }
            return create_mro_and_metaclass_mro_shape_and_contents_validity_cell_slow(
                thread);
        }
        void invalidate_lookup_validity_cells();
        ALWAYSINLINE DescriptorProtocol
        get_or_create_descriptor_protocol(ThreadState *thread)
        {
            ValidityCell *cell = current_mro_shape_and_contents_validity_cell();
            if(likely(descriptor_protocol_.has_value() && cell != nullptr &&
                      cell->is_valid()))
            {
                return *descriptor_protocol_;
            }
            return create_descriptor_protocol_slow(thread);
        }
        Function *current_constructor_thunk() const
        {
            return constructor_thunk.extract();
        }
        ALWAYSINLINE Expected<ConstructorThunkLookup>
        get_or_create_constructor_thunk(ThreadState *thread)
        {
            ValidityCell *cell = mro_shape_and_contents_validity_cell.extract();
            Function *thunk = constructor_thunk.extract();
            if(likely(thunk != nullptr && cell != nullptr && cell->is_valid()))
            {
                return Expected<ConstructorThunkLookup>::ok(
                    ConstructorThunkLookup{thunk, cell});
            }
            return create_constructor_thunk_slow(thread);
        }

    private:
        static constexpr uint32_t class_extra_inline_attribute_slot_count =
            class_inline_storage_slot_count - class_metadata_slot_count;

        void install_instance_root_shape_from_builder(
            const ShapeRootDescriptor *descriptors, uint32_t descriptor_count,
            int32_t next_slot_index, uint32_t present_count,
            ShapeFlags shape_flags);

        Value make_bases_tuple(ThreadState *thread,
                               ClassObject *single_base) const;
        static Expected<void> validate_bases(ThreadState *thread,
                                             TValue<Tuple> bases);
        NOINLINE ValidityCell *
        create_mro_shape_and_contents_validity_cell_slow(ThreadState *thread);
        NOINLINE ValidityCell *
        create_mro_and_metaclass_mro_shape_and_contents_validity_cell_slow(
            ThreadState *thread);
        NOINLINE DescriptorProtocol
        create_descriptor_protocol_slow(ThreadState *thread);
        NOINLINE Expected<ConstructorThunkLookup>
        create_constructor_thunk_slow(ThreadState *thread);
        void attach_validity_cell_to_bases(ThreadState *thread,
                                           ValidityCell *cell) const;
        void attach_mro_validity_cell(ThreadState *thread, ValidityCell *cell);

        Member<TValue<String>> name;
        Member<Value> bases;
        Member<Value> mro;
        Value class_extra_inline_attribute_slots
            [class_extra_inline_attribute_slot_count];
        MemberHeapPtr<ValidityCell> mro_shape_and_contents_validity_cell;
        MemberHeapPtr<ValidityCell>
            mro_and_metaclass_mro_shape_and_contents_validity_cell;
        WeakValidityCellArray attached_mro_shape_and_contents_validity_cells;
        MemberHeapPtr<Shape> instance_root_shape;
        MemberHeapPtr<Function> constructor_thunk;
        uint32_t instance_inline_slot_count;
        NativeLayoutId instance_native_layout_id_;
        SubclassPolicy subclass_policy_;
        std::optional<DescriptorProtocol> descriptor_protocol_;

        static ClassObject *make_bootstrap_builtin_class(
            VirtualMachine *vm, TValue<String> name,
            uint32_t instance_inline_slot_count,
            const BuiltinClassMethod *methods, uint32_t method_count,
            NativeLayoutId instance_native_layout_id,
            SubclassPolicy subclass_policy, ShapeFlags instance_shape_flags);

    public:
        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(
            ClassObject, InlineSlotObject,
            3 + class_extra_inline_attribute_slot_count + 2 +
                WeakValidityCellArray::embedded_value_count + 2);
        CL_DECLARE_STATIC_OBJECT_SIZE(ClassObject);
    };

    ALWAYSINLINE void
    Object::initialize_shape_for_class(ClassObject *class_object,
                                       NativeLayoutId native_layout_id)
    {
        assert(class_object != nullptr);
        assert(class_object->instance_native_layout_id() == native_layout_id);
        Shape *instance_root_shape = class_object->get_instance_root_shape();
        assert(instance_root_shape != nullptr);
        assert(class_object->get_instance_inline_slot_capacity() ==
               instance_root_shape->get_inline_slot_capacity());
        initialize_shape(instance_root_shape, native_layout_id);
    }

    ALWAYSINLINE void
    Object::install_initial_shape(Shape *instance_root_shape,
                                  NativeLayoutId native_layout_id)
    {
        assert(shape == nullptr);
        assert(instance_root_shape != nullptr);
        assert(native_inline_slot_capacity_is_valid(
            native_layout_id, instance_root_shape->get_inline_slot_capacity()));
        ClassObject *cls = instance_root_shape->get_class();
        assert(cls != nullptr);
        assert(cls->instance_native_layout_id() == native_layout_id);
        assert(cls->get_instance_inline_slot_capacity() ==
               instance_root_shape->get_inline_slot_capacity());
        (void)cls;

        // GC-invariant: Shapes are always allocated old.
        shape = instance_root_shape;
    }

    ALWAYSINLINE void Object::initialize_shape(Shape *instance_root_shape,
                                               NativeLayoutId native_layout_id)
    {
        install_initial_shape(instance_root_shape, native_layout_id);
        if(!native_layout_has_inline_slots(native_layout_id) ||
           native_layout_id == NativeLayoutId::Instance)
        {
            return;
        }

        int32_t next_slot_index = instance_root_shape->get_next_slot_index();
        assert(next_slot_index >= 0);
        assert(uint32_t(next_slot_index) <=
               instance_root_shape->get_inline_slot_capacity());

        for(uint32_t slot_idx = 0; slot_idx < uint32_t(next_slot_index);
            ++slot_idx)
        {
            inline_slot_base()[slot_idx] = Value::not_present();
        }
    }

    ALWAYSINLINE Object::Object(Shape *initial_shape,
                                NativeLayoutId native_layout_id)
        : HeapObject(native_layout_id), shape(nullptr),
          overflow_storage(nullptr)
    {
        install_initial_shape(initial_shape, native_layout_id);
    }

    ALWAYSINLINE
    InlineSlotObject::InlineSlotObject(Shape *initial_shape,
                                       NativeLayoutId native_layout_id)
        : Object(BootstrapObjectTag{}, native_layout_id)
    {
        initialize_shape(initial_shape, native_layout_id);
    }

    ALWAYSINLINE
    InlineSlotObject::InlineSlotObject(Shape *initial_shape,
                                       NativeLayoutId native_layout_id,
                                       InlineSlotsByDerivedConstructorTag)
        : Object(initial_shape, native_layout_id)
    {
    }

    bool is_subclass_of(const ClassObject *cls, ClassObject *base);
    bool is_instance_of(Object *obj, ClassObject *cls);
    BuiltinClassDefinition make_type_class(VirtualMachine *vm);
    void install_type_class_methods(VirtualMachine *vm);

}  // namespace cl

#endif  // CL_CLASS_OBJECT_H
