#include "object_model/class_object.h"
#include "builtin_types/hash.h"
#include "builtin_types/io_base.h"
#include "builtin_types/property.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "gc/write_barrier.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/constructor_thunk.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/shape_key.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <algorithm>
#include <deque>
#include <iterator>
#include <vector>

namespace cl
{
    static ValidityCellDependencyMutability
    mro_dependency_mutability(const ClassObject *cls)
    {
        Tuple *mro = native_cast<Tuple>(cls->get_mro_value());
        for(size_t index = 0; index < mro->size(); ++index)
        {
            ClassObject *mro_class =
                native_cast<ClassObject>(mro->item_unchecked(index));
            if(!mro_class->get_shape()->has_flag(ShapeFlag::IsImmutable))
            {
                return ValidityCellDependencyMutability::Mutable;
            }
        }
        return ValidityCellDependencyMutability::Immutable;
    }

    static std::deque<ClassObject *> class_deque_from_tuple(const Tuple *tuple)
    {
        std::vector<ClassObject *> vector =
            vector_from_tuple<ClassObject>(tuple);
        return std::deque<ClassObject *>(vector.begin(), vector.end());
    }

    static bool
    appears_in_any_tail(ClassObject *candidate,
                        const std::vector<std::deque<ClassObject *>> &sequences)
    {
        for(const std::deque<ClassObject *> &sequence: sequences)
        {
            if(sequence.size() <= 1)
            {
                continue;
            }
            if(std::find(sequence.begin() + 1, sequence.end(), candidate) !=
               sequence.end())
            {
                return true;
            }
        }
        return false;
    }

    static ClassObject *find_c3_merge_candidate(
        const std::vector<std::deque<ClassObject *>> &sequences,
        bool &has_remaining)
    {
        has_remaining = false;
        for(const std::deque<ClassObject *> &sequence: sequences)
        {
            if(sequence.empty())
            {
                continue;
            }
            has_remaining = true;

            ClassObject *candidate = sequence.front();
            if(!appears_in_any_tail(candidate, sequences))
            {
                return candidate;
            }
        }
        return nullptr;
    }

    static void
    remove_c3_merge_candidate(ClassObject *candidate,
                              std::vector<std::deque<ClassObject *>> &sequences)
    {
        for(std::deque<ClassObject *> &sequence: sequences)
        {
            while(!sequence.empty() && sequence.front() == candidate)
            {
                sequence.pop_front();
            }
        }
    }

    bool is_subclass_of(const ClassObject *cls, ClassObject *base)
    {
        if(cls == base)
        {
            return true;
        }

        Value mro_value = cls->get_mro_value();
        if(!has_native_layout<Tuple>(mro_value))
        {
            return false;
        }

        Tuple *mro = mro_value.get_ptr<Tuple>();
        for(size_t idx = 0; idx < mro->size(); ++idx)
        {
            if(mro->item_unchecked(idx) == Value::from_oop(base))
            {
                return true;
            }
        }
        return false;
    }

    bool is_instance_of(Object *obj, ClassObject *cls)
    {
        return is_subclass_of(obj->get_shape()->get_class(), cls);
    }

    static Expected<TValue<Tuple>>
    compute_mro(ThreadState *thread, ClassObject *cls, const Tuple *bases)
    {
        TValue<String> dunder_mro_name =
            thread->get_machine()->get_or_create_interned_string_value(
                L"__mro__");
        std::vector<std::deque<ClassObject *>> sequences;
        sequences.reserve(bases->size() + 1);
        for(size_t base_idx = 0; base_idx < bases->size(); ++base_idx)
        {
            ClassObject *base =
                native_cast<ClassObject>(bases->item_unchecked(base_idx));
            Value base_mro_value = base->get_own_property(dunder_mro_name);
            sequences.push_back(
                class_deque_from_tuple(native_cast<Tuple>(base_mro_value)));
        }
        sequences.push_back(class_deque_from_tuple(bases));

        std::vector<ClassObject *> linearized;
        linearized.push_back(cls);

        while(true)
        {
            bool has_remaining = false;
            ClassObject *candidate =
                find_c3_merge_candidate(sequences, has_remaining);
            if(!has_remaining)
            {
                break;
            }
            if(candidate == nullptr)
            {
                return Expected<TValue<Tuple>>::raise_exception(
                    thread, L"TypeError",
                    L"cannot create a consistent method resolution order");
            }

            linearized.push_back(candidate);
            remove_c3_merge_candidate(candidate, sequences);
        }

        return Expected<TValue<Tuple>>::ok(TValue<Tuple>::from_value_assumed(
            tuple_from_vector<ClassObject>(thread, linearized)));
    }

    Expected<InstanceStorageSelection>
    select_instance_storage(ThreadState *thread, TValue<Tuple> mro,
                            uint32_t ordinary_instance_capacity)
    {
        assert(!mro.extract()->empty());
        InstanceStorageSelection selected{nullptr, NativeLayoutId::Instance,
                                          ordinary_instance_capacity};
        for(size_t idx = 1; idx < mro.extract()->size(); ++idx)
        {
            ClassObject *ancestor =
                native_cast<ClassObject>(mro.extract()->item_unchecked(idx));
            NativeLayoutId layout = ancestor->instance_native_layout_id();
            if(layout == NativeLayoutId::Instance)
            {
                continue;
            }
            if(selected.builtin_provider == nullptr)
            {
                selected = {ancestor, layout,
                            ancestor->get_instance_inline_slot_capacity()};
                continue;
            }
            if(is_io_base_layout(layout) && is_io_base_layout(selected.layout))
            {
                // RawIOBase and BufferedIOBase add no storage to IOBase.
                // Either can provide their shared prefix in a mixed MRO;
                // FileIO requires the larger descriptor-bearing layout.
                if(layout == NativeLayoutId::FileIO ||
                   (selected.layout == NativeLayoutId::IOBase &&
                    layout != NativeLayoutId::IOBase))
                    selected = {ancestor, layout,
                                ancestor->get_instance_inline_slot_capacity()};
                continue;
            }
            if(layout == selected.layout ||
               ((selected.layout == NativeLayoutId::StopIteration ||
                 selected.layout == NativeLayoutId::OSError) &&
                layout == NativeLayoutId::Exception))
            {
                continue;
            }
            if(selected.layout == NativeLayoutId::Exception &&
               (layout == NativeLayoutId::StopIteration ||
                layout == NativeLayoutId::OSError))
            {
                selected = {ancestor, layout,
                            ancestor->get_instance_inline_slot_capacity()};
                continue;
            }
            return Expected<InstanceStorageSelection>::raise_exception(
                thread, L"TypeError", L"incompatible native instance layouts");
        }
        return Expected<InstanceStorageSelection>::ok(selected);
    }

    Expected<void> ClassObject::validate_bases(ThreadState *thread,
                                               TValue<Tuple> bases)
    {
        Tuple *bases_tuple = bases.extract();
        std::vector<ClassObject *> seen_bases;
        seen_bases.reserve(bases_tuple->size());
        for(size_t idx = 0; idx < bases_tuple->size(); ++idx)
        {
            ClassObject *base =
                try_native_cast<ClassObject>(bases_tuple->item_unchecked(idx));
            if(base == nullptr)
            {
                return Expected<void>::raise_exception(
                    thread, L"TypeError", L"class bases must be class objects");
            }
            if(!base->allows_subclasses())
            {
                return Expected<void>::raise_exception(
                    thread, L"TypeError",
                    L"type is not an acceptable base type");
            }
            if(std::find(seen_bases.begin(), seen_bases.end(), base) !=
               seen_bases.end())
            {
                return Expected<void>::raise_exception(thread, L"TypeError",
                                                       L"duplicate base class");
            }
            seen_bases.push_back(base);
        }
        return Expected<void>::ok();
    }

    ClassObject::ClassObject(ThreadState *thread, BootstrapObjectTag,
                             TValue<String> _name,
                             uint32_t _instance_inline_slot_count,
                             ClassObject *single_base,
                             NativeLayoutId _instance_native_layout_id,
                             ShapeFlags class_shape_flags,
                             ShapeFlags instance_shape_flags)
        : InlineSlotObject(BootstrapObjectTag{}, native_layout), name(_name),
          bases(Value::not_present()), mro(Value::not_present()),
          mro_shape_and_contents_validity_cell(nullptr),
          mro_and_metaclass_mro_shape_and_contents_validity_cell(nullptr),
          attached_mro_shape_and_contents_validity_cells(thread),
          instance_root_shape(nullptr), constructor_thunk(nullptr),
          instance_inline_slot_count(_instance_inline_slot_count),
          instance_native_layout_id_(_instance_native_layout_id),
          subclass_policy_(SubclassPolicy::Allowed)
    {
        VirtualMachine *vm = thread->get_machine();
        BuiltinInstanceShapeBuilder(
            vm, this, BuiltinInstanceShapeDefaults::DunderClassAndDict, 0)
            .install(instance_shape_flags);

        TValue<String> dunder_class_name = vm->dunder_name(DunderName::Class);
        TValue<String> dunder_dict_name =
            vm->get_or_create_interned_string_value(L"__dict__");
        TValue<String> dunder_name_name =
            vm->get_or_create_interned_string_value(L"__name__");
        TValue<String> dunder_bases_name =
            vm->get_or_create_interned_string_value(L"__bases__");
        TValue<String> dunder_mro_name =
            vm->get_or_create_interned_string_value(L"__mro__");
        TValue<String> dunder_new_name = vm->dunder_name(DunderName::New);
        TValue<String> dunder_init_name = vm->dunder_name(DunderName::Init);
        DescriptorFlags class_metadata_flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        DescriptorFlags class_value_flags =
            class_metadata_flags |
            descriptor_flag(DescriptorFlag::SpecialRead) |
            descriptor_flag(DescriptorFlag::SpecialMutate);
        DescriptorFlags class_dict_flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot) |
            descriptor_flag(DescriptorFlag::SpecialRead) |
            descriptor_flag(DescriptorFlag::SpecialMutate);
        DescriptorFlags class_predefined_flags =
            descriptor_flag(DescriptorFlag::StableSlot);
        ShapeRootDescriptor descriptors[class_predefined_descriptor_count] = {
            ShapeRootDescriptor{
                dunder_class_name,
                DescriptorInfo::make(StorageLocation::not_found(),
                                     class_value_flags,
                                     DescriptorSpecialKind::ShapeClass)},
            ShapeRootDescriptor{
                dunder_dict_name,
                DescriptorInfo::make(StorageLocation::not_found(),
                                     class_dict_flags,
                                     DescriptorSpecialKind::SlotDict)},
            ShapeRootDescriptor{
                dunder_name_name,
                DescriptorInfo::make(StorageLocation{class_metadata_slot_name,
                                                     StorageKind::Inline},
                                     class_metadata_flags)},
            ShapeRootDescriptor{
                dunder_bases_name,
                DescriptorInfo::make(StorageLocation{class_metadata_slot_bases,
                                                     StorageKind::Inline},
                                     class_metadata_flags)},
            ShapeRootDescriptor{
                dunder_mro_name,
                DescriptorInfo::make(StorageLocation{class_metadata_slot_mro,
                                                     StorageKind::Inline},
                                     class_metadata_flags)},
            ShapeRootDescriptor{
                dunder_new_name,
                DescriptorInfo::make(StorageLocation{class_predefined_slot_new,
                                                     StorageKind::Inline},
                                     class_predefined_flags)},
            ShapeRootDescriptor{
                dunder_init_name,
                DescriptorInfo::make(StorageLocation{class_predefined_slot_init,
                                                     StorageKind::Inline},
                                     class_predefined_flags)},
        };
        set_shape(thread,
                  Shape::make_root_with_descriptors(
                      TValue<ClassObject>::from_oop(this), descriptors,
                      class_predefined_descriptor_count,
                      class_predefined_slot_count,
                      class_metadata_slot_count + 2,
                      class_inline_storage_slot_count, class_shape_flags));

        for(uint32_t slot_idx = 0;
            slot_idx < class_extra_inline_attribute_slot_count; ++slot_idx)
        {
            class_extra_inline_attribute_slots[slot_idx] = Value::not_present();
        }
        if(single_base == nullptr)
        {
            bases = Value::None();
            mro = Value::None();
        }
        else
        {
            Value bases_tuple = make_bases_tuple(thread, single_base);
            bases = bases_tuple;
            Expected<TValue<Tuple>> computed_mro =
                compute_mro(thread, this, native_cast<Tuple>(bases_tuple));
            assert(computed_mro.has_value());
            mro = computed_mro.value().raw_value();
        }
    }

    ClassObject::ClassObject(ThreadState *thread, ClassObject *metaclass,
                             TValue<String> _name,
                             uint32_t _instance_inline_slot_count,
                             ClassObject *single_base,
                             NativeLayoutId instance_native_layout_id,
                             ShapeFlags class_shape_flags,
                             ShapeFlags instance_shape_flags)
        : ClassObject(thread, BootstrapObjectTag{}, _name,
                      _instance_inline_slot_count, single_base,
                      instance_native_layout_id, class_shape_flags,
                      instance_shape_flags)
    {
        install_bootstrap_class(thread, metaclass);
    }

    ClassObject::ClassObject(ThreadState *thread, TValue<String> _name,
                             uint32_t _instance_inline_slot_count,
                             ClassObject *single_base,
                             NativeLayoutId instance_native_layout_id,
                             ShapeFlags class_shape_flags,
                             ShapeFlags instance_shape_flags)
        : ClassObject(thread, thread->get_machine()->type_class(), _name,
                      _instance_inline_slot_count, single_base,
                      instance_native_layout_id, class_shape_flags,
                      instance_shape_flags)
    {
    }

    Expected<TValue<ClassObject>>
    ClassObject::make(ThreadState *thread, ClassObject *metaclass,
                      TValue<String> name, uint32_t instance_inline_slot_count,
                      TValue<Tuple> bases, ShapeFlags class_shape_flags,
                      ShapeFlags instance_shape_flags)
    {
        auto fresh = thread->make_internal_value<ClassObject>(
            thread, BootstrapObjectTag{}, name, instance_inline_slot_count,
            nullptr, NativeLayoutId::Instance, class_shape_flags,
            instance_shape_flags);
        StackRoot<TValue<ClassObject>> cls(thread, fresh);
        fresh.extract()->install_bootstrap_class(thread, metaclass);
        CL_TRY(validate_bases(thread, bases));
        fresh.extract()->bases = bases.raw_value();
        fresh.extract()->mro =
            CL_TRY(compute_mro(thread, fresh.extract(), bases.extract()))
                .raw_value();
        InstanceStorageSelection storage = CL_TRY(select_instance_storage(
            thread, TValue<Tuple>::from_value_assumed(cls.extract()->mro),
            instance_inline_slot_count));
        if(storage.builtin_provider != nullptr)
        {
            Shape *source = storage.builtin_provider->get_instance_root_shape();
            std::vector<ShapeRootDescriptor> descriptors;
            descriptors.reserve(source->property_count());
            for(uint32_t idx = 0; idx < source->property_count(); ++idx)
            {
                descriptors.push_back({source->get_property_name(idx),
                                       source->get_descriptor_info(idx)});
            }
            ShapeFlags permission_flags = immutable_shape_flags();
            ShapeFlags flags =
                (source->flags() & ~permission_flags) | instance_shape_flags;
            Shape *root = Shape::make_root_with_descriptors(
                cls.value(), descriptors.data(), descriptors.size(),
                source->get_next_slot_index(), source->present_count(),
                storage.inline_slot_capacity, flags);
            cls.extract()->instance_native_layout_id_ = storage.layout;
            cls.extract()->instance_inline_slot_count =
                storage.inline_slot_capacity;
            cls.extract()->instance_root_shape = root;
        }
        return Expected<TValue<ClassObject>>::ok(cls.value());
    }

    ClassObject *ClassObject::make_bootstrap_builtin_class(
        VirtualMachine *vm, TValue<String> name,
        uint32_t instance_inline_slot_count, const BuiltinClassMethod *methods,
        uint32_t method_count, NativeLayoutId instance_native_layout_id,
        SubclassPolicy subclass_policy, ShapeFlags instance_shape_flags)
    {
        ShapeFlags class_shape_flags = shape_flag(ShapeFlag::IsClassObject);
        ClassObject *type = vm->type_class();
        assert(type != nullptr);
        ClassObject *cls = vm->make_immortal_internal_raw<ClassObject>(
            vm->get_default_thread(), BootstrapObjectTag{}, name,
            instance_inline_slot_count, nullptr, instance_native_layout_id,
            class_shape_flags, instance_shape_flags);
        cls->install_bootstrap_class(vm->get_default_thread(), type);

        cls->subclass_policy_ = subclass_policy;

        DescriptorFlags method_flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        for(uint32_t method_idx = 0; method_idx < method_count; ++method_idx)
        {
            bool stored = cls->define_own_property(
                vm->get_default_thread(), methods[method_idx].name,
                methods[method_idx].value, method_flags);
            assert(stored);
            (void)stored;
        }

        return cls;
    }

    ClassObject *ClassObject::make_builtin_class(
        VirtualMachine *vm, TValue<String> name,
        uint32_t instance_inline_slot_count, const BuiltinClassMethod *methods,
        uint32_t method_count, ClassObject *single_base,
        NativeLayoutId instance_native_layout_id,
        SubclassPolicy subclass_policy, ShapeFlags instance_shape_flags)
    {
        ShapeFlags class_shape_flags = shape_flag(ShapeFlag::IsClassObject);
        ClassObject *type = vm->type_class();
        assert(type != nullptr);
        ClassObject *cls = vm->make_immortal_internal_raw<ClassObject>(
            vm->get_default_thread(), type, name, instance_inline_slot_count,
            single_base, instance_native_layout_id, class_shape_flags,
            instance_shape_flags);

        cls->subclass_policy_ = subclass_policy;

        DescriptorFlags method_flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        for(uint32_t method_idx = 0; method_idx < method_count; ++method_idx)
        {
            bool stored = cls->define_own_property(
                vm->get_default_thread(), methods[method_idx].name,
                methods[method_idx].value, method_flags);
            assert(stored);
            (void)stored;
        }

        return cls;
    }

    void ClassObject::freeze(ThreadState *thread)
    {
        Shape *shape = get_shape();
        assert(shape->has_flag(ShapeFlag::IsClassObject));
        assert(!shape->has_flag(ShapeFlag::IsImmutable));
        set_shape(thread, shape->clone_with_flags(shape->flags() |
                                                  immutable_shape_flags()));
    }

    void ClassObject::validate_inline_slot_layout()
    {
        static_assert(sizeof(Member<TValue<String>>) == sizeof(Value));
        static_assert(sizeof(Member<Value>) == sizeof(Value));
        static_assert(CL_OFFSETOF(ClassObject, name) ==
                      sizeof(InlineSlotObject));
        static_assert(CL_OFFSETOF(ClassObject, bases) ==
                      CL_OFFSETOF(ClassObject, name) +
                          class_metadata_slot_bases * sizeof(Value));
        static_assert(CL_OFFSETOF(ClassObject, mro) ==
                      CL_OFFSETOF(ClassObject, name) +
                          class_metadata_slot_mro * sizeof(Value));
        static_assert(
            CL_OFFSETOF(ClassObject, class_extra_inline_attribute_slots) ==
            CL_OFFSETOF(ClassObject, name) +
                class_metadata_slot_count * sizeof(Value));
        static_assert(
            CL_OFFSETOF(ClassObject, mro_shape_and_contents_validity_cell) ==
            CL_OFFSETOF(ClassObject, name) +
                class_inline_storage_slot_count * sizeof(Value));
        static_assert(
            CL_OFFSETOF(
                ClassObject,
                mro_and_metaclass_mro_shape_and_contents_validity_cell) ==
            CL_OFFSETOF(ClassObject, name) +
                (class_inline_storage_slot_count + 1) * sizeof(Value));
        static_assert(
            CL_OFFSETOF(ClassObject,
                        attached_mro_shape_and_contents_validity_cells) ==
            CL_OFFSETOF(ClassObject, name) +
                (class_inline_storage_slot_count + 2) * sizeof(Value));
        static_assert(CL_OFFSETOF(ClassObject, instance_root_shape) ==
                      CL_OFFSETOF(ClassObject, name) +
                          (class_inline_storage_slot_count + 2 +
                           WeakValidityCellArray::embedded_value_count) *
                              sizeof(Value));
        static_assert(CL_OFFSETOF(ClassObject, constructor_thunk) ==
                      CL_OFFSETOF(ClassObject, name) +
                          (class_inline_storage_slot_count + 2 +
                           WeakValidityCellArray::embedded_value_count + 1) *
                              sizeof(Value));
    }

    BuiltinClassDefinition make_type_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::ClassObject};
        ShapeFlags class_shape_flags = shape_flag(ShapeFlag::IsClassObject);
        ClassObject::validate_inline_slot_layout();
        ClassObject *cls = vm->make_immortal_internal_raw<ClassObject>(
            vm->get_default_thread(), BootstrapObjectTag{},
            vm->get_or_create_interned_string_value(L"type"),
            ClassObject::class_inline_storage_slot_count, nullptr,
            NativeLayoutId::ClassObject, class_shape_flags,
            fixed_attribute_shape_flags());
        cls->install_bootstrap_class(vm->get_default_thread(), cls);
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    static Value type_hash(TValue<ClassObject> cls)
    {
        // The instance root shape is installed before the class is exposed.
        // Unlike the class itself, it stays at the same address through GC.
        const Shape *root = cls.extract()->get_instance_root_shape();
        const auto address = reinterpret_cast<uintptr_t>(root);
        return canonicalize_nonnegative_raw_hash(address >> value_tag_bits)
            .raw_value();
    }

    [[nodiscard]] static Value native_type_hash(ThreadState *thread, Value self)
    {
        if(!has_native_layout<ClassObject>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"type.__hash__ expects a class receiver");
        }
        return type_hash(TValue<ClassObject>::from_value_assumed(self));
    }

    static Value trusted_type_hash(ThreadState *, Value self)
    {
        return type_hash(TValue<ClassObject>::from_value_assumed(self));
    }

    using TypeHashHandler =
        TrustedHandlerDefinition<trusted_type_hash,
                                 TrustedHandlerEffects::None>;

    class TypeHashResolver final
        : public TrustedHandlerResolverBase<TypeHashHandler>
    {
    public:
        static TrustedResolution resolve(VirtualMachine *vm, ShapeKey receiver,
                                         ShapeKey,
                                         TrustedHandlerOperandOrder order,
                                         TrustedHandlerArity arity)
        {
            if(arity != TrustedHandlerArity::Unary ||
               order != TrustedHandlerOperandOrder::Normal ||
               receiver.is_inline() ||
               vm->shape_for_key(receiver)->get_class() != vm->type_class())
            {
                return TrustedResolution::no_trusted_handler_call_untrusted();
            }
            return TypeHashHandler::resolution();
        }
    };

    void install_type_class_methods(VirtualMachine *vm)
    {
        const BuiltinIntrinsicMethod methods[] = {
            with_trusted_handler_resolver<TypeHashResolver>(
                vm, builtin_intrinsic_method(L"__hash__", native_type_hash,
                                             L"Return hash(self).")),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->type_class(), methods,
                                              std::size(methods)),
            "installing type intrinsic methods");
    }

    void ClassObject::install_instance_root_shape_from_builder(
        const ShapeRootDescriptor *descriptors, uint32_t descriptor_count,
        int32_t next_slot_index, uint32_t present_count, ShapeFlags shape_flags)
    {
        instance_root_shape = Shape::make_root_with_descriptors(
            TValue<ClassObject>::from_oop(this), descriptors, descriptor_count,
            next_slot_index, present_count, instance_inline_slot_count,
            shape_flags);
    }

    static DescriptorFlags dunder_class_descriptor_flags()
    {
        return descriptor_flag(DescriptorFlag::ReadOnly) |
               descriptor_flag(DescriptorFlag::StableSlot) |
               descriptor_flag(DescriptorFlag::SpecialRead) |
               descriptor_flag(DescriptorFlag::SpecialMutate);
    }

    static DescriptorFlags dunder_dict_descriptor_flags()
    {
        return descriptor_flag(DescriptorFlag::ReadOnly) |
               descriptor_flag(DescriptorFlag::StableSlot) |
               descriptor_flag(DescriptorFlag::SpecialRead) |
               descriptor_flag(DescriptorFlag::SpecialMutate);
    }

    BuiltinInstanceShapeBuilder::BuiltinInstanceShapeBuilder(
        VirtualMachine *_vm, ClassObject *_cls,
        BuiltinInstanceShapeDefaults defaults, uint32_t _predefined_slot_count)
        : vm(_vm), cls(_cls), predefined_slot_count(_predefined_slot_count),
          descriptors(), declared_slots(_predefined_slot_count, false),
          declared_slot_count(0), declared_slot_index_sum(0)
    {
        assert(cls != nullptr);
        switch(defaults)
        {
            case BuiltinInstanceShapeDefaults::None:
                break;
            case BuiltinInstanceShapeDefaults::DunderClass:
            case BuiltinInstanceShapeDefaults::DunderClassAndDict:
                add_descriptor(
                    vm->dunder_name(DunderName::Class),
                    DescriptorInfo::make(StorageLocation::not_found(),
                                         dunder_class_descriptor_flags(),
                                         DescriptorSpecialKind::ShapeClass));
                break;
        }
        if(defaults == BuiltinInstanceShapeDefaults::DunderClassAndDict)
        {
            add_descriptor(
                vm->get_or_create_interned_string_value(L"__dict__"),
                DescriptorInfo::make(StorageLocation::not_found(),
                                     dunder_dict_descriptor_flags(),
                                     DescriptorSpecialKind::SlotDict));
        }
    }

    BuiltinInstanceShapeBuilder &
    BuiltinInstanceShapeBuilder::add_slot(const wchar_t *name,
                                          uint32_t slot_index)
    {
        return add_slot(vm->get_or_create_interned_string_value(name),
                        slot_index);
    }

    BuiltinInstanceShapeBuilder &
    BuiltinInstanceShapeBuilder::add_slot(TValue<String> name,
                                          uint32_t slot_index)
    {
        return add_slot(name, slot_index,
                        descriptor_flag(DescriptorFlag::StableSlot));
    }

    BuiltinInstanceShapeBuilder &BuiltinInstanceShapeBuilder::add_slot(
        TValue<String> name, uint32_t slot_index, DescriptorFlags flags)
    {
        reserve_slot(slot_index);
        return add_descriptor(
            name, DescriptorInfo::make(
                      StorageLocation{int32_t(slot_index), StorageKind::Inline},
                      flags));
    }

    BuiltinInstanceShapeBuilder &
    BuiltinInstanceShapeBuilder::reserve_slot(uint32_t slot_index)
    {
        assert(slot_index < predefined_slot_count);
        assert(!declared_slots[slot_index]);
        declared_slots[slot_index] = true;
        ++declared_slot_count;
        declared_slot_index_sum += slot_index;
        return *this;
    }

    BuiltinInstanceShapeBuilder &
    BuiltinInstanceShapeBuilder::add_descriptor(TValue<String> name,
                                                DescriptorInfo info)
    {
        descriptors.push_back(ShapeRootDescriptor{name, info});
        return *this;
    }

    void BuiltinInstanceShapeBuilder::install(ShapeFlags shape_flags,
                                              uint32_t latent_count)
    {
        assert(latent_count <= descriptors.size());
        for(const ShapeRootDescriptor &descriptor: descriptors)
        {
            DescriptorInfo info = descriptor.info;
            if(info.physical_idx < 0)
            {
                continue;
            }
            assert(info.kind == StorageKind::Inline);
            assert(uint32_t(info.physical_idx) < predefined_slot_count);
            assert(declared_slots[info.physical_idx]);
        }
        assert(declared_slot_count == predefined_slot_count);
        assert(declared_slot_index_sum == uint64_t(predefined_slot_count) *
                                              (predefined_slot_count - 1) / 2);
        cls->install_instance_root_shape_from_builder(
            descriptors.data(), uint32_t(descriptors.size()),
            int32_t(predefined_slot_count),
            uint32_t(descriptors.size()) - latent_count, shape_flags);
    }

    void ClassObject::install_bootstrap_inheritance(ThreadState *thread,
                                                    Value bases_tuple,
                                                    Value mro_tuple)
    {
        assert(has_native_layout<Tuple>(bases_tuple));
        assert(has_native_layout<Tuple>(mro_tuple));
        ensure_write_barrier(thread, this);
        bases = bases_tuple;
        mro = mro_tuple;
        invalidate_lookup_validity_cells();
    }

    ValidityCell *ClassObject::create_mro_shape_and_contents_validity_cell_slow(
        ThreadState *thread)
    {
        // A base may have invalidated our cell without running our invalidator.
        // Drop both cached results before publishing a fresh cell.
        constructor_thunk = nullptr;
        descriptor_protocol_.reset();
        auto *cell = thread->make_internal_raw<ValidityCell>(
            mro_dependency_mutability(this));
        barrier_store<BarrierStrategy::OwnerOnly>(
            thread, this, &ClassObject::mro_shape_and_contents_validity_cell,
            cell);
        attach_validity_cell_to_bases(thread, cell);

        return cell;
    }

    ValidityCell *ClassObject::
        create_mro_and_metaclass_mro_shape_and_contents_validity_cell_slow(
            ThreadState *thread)
    {
        ValidityCellDependencyMutability dependency_mutability =
            mro_dependency_mutability(this);
        ClassObject *metaclass = get_shape()->get_class();
        if(dependency_mutability ==
               ValidityCellDependencyMutability::Immutable &&
           metaclass != this)
        {
            dependency_mutability = mro_dependency_mutability(metaclass);
        }
        auto *cell =
            thread->make_internal_raw<ValidityCell>(dependency_mutability);
        barrier_store<BarrierStrategy::OwnerOnly>(
            thread, this,
            &ClassObject::
                mro_and_metaclass_mro_shape_and_contents_validity_cell,
            cell);
        attach_validity_cell_to_bases(thread, cell);

        if(metaclass != this)
        {
            Tuple *metaclass_mro =
                native_cast<Tuple>(metaclass->get_mro_value());
            for(size_t idx = 0; idx < metaclass_mro->size(); ++idx)
            {
                ClassObject *dependency = native_cast<ClassObject>(
                    metaclass_mro->item_unchecked(idx));
                // The class MRO already covers shared ancestors. The owner
                // invalidates its own cell directly.
                if(!is_subclass_of(this, dependency))
                {
                    dependency->attach_mro_validity_cell(thread, cell);
                }
            }
        }

        return cell;
    }

    void ClassObject::attach_validity_cell_to_bases(ThreadState *thread,
                                                    ValidityCell *cell) const
    {
        Tuple *class_mro = native_cast<Tuple>(get_mro_value());
        for(size_t idx = 1; idx < class_mro->size(); ++idx)
        {
            native_cast<ClassObject>(class_mro->item_unchecked(idx))
                ->attach_mro_validity_cell(thread, cell);
        }
    }

    void ClassObject::attach_mro_validity_cell(ThreadState *thread,
                                               ValidityCell *cell)
    {
        attached_mro_shape_and_contents_validity_cells.attach(thread, this,
                                                              cell);
    }

    void ClassObject::invalidate_lookup_validity_cells()
    {
        constructor_thunk = nullptr;
        descriptor_protocol_.reset();
        attached_mro_shape_and_contents_validity_cells.invalidate_all();
        if(mro_shape_and_contents_validity_cell != nullptr)
        {
            mro_shape_and_contents_validity_cell->invalidate();
            mro_shape_and_contents_validity_cell = nullptr;
        }
        if(mro_and_metaclass_mro_shape_and_contents_validity_cell != nullptr)
        {
            mro_and_metaclass_mro_shape_and_contents_validity_cell
                ->invalidate();
            mro_and_metaclass_mro_shape_and_contents_validity_cell = nullptr;
        }
    }

    DescriptorProtocol
    ClassObject::create_descriptor_protocol_slow(ThreadState *thread)
    {
        get_or_create_mro_shape_and_contents_validity_cell(thread);
        descriptor_protocol_ = DescriptorProtocol::classify(thread, this);
        return *descriptor_protocol_;
    }

    Expected<ConstructorThunkLookup>
    ClassObject::create_constructor_thunk_slow(ThreadState *thread)
    {
        auto *vm = thread->get_machine();
        if(get_shape()->get_class() != vm->type_class())
        {
            return Expected<ConstructorThunkLookup>::ok(
                ConstructorThunkLookup{nullptr, nullptr});
        }

        ValidityCell *lookup_cell =
            get_or_create_mro_shape_and_contents_validity_cell(thread);
        Function *existing = constructor_thunk.extract();
        if(existing != nullptr && lookup_cell->is_valid())
        {
            return Expected<ConstructorThunkLookup>::ok(
                ConstructorThunkLookup{existing, lookup_cell});
        }

        auto cache_thunk = [this, thread, lookup_cell](TValue<Function> thunk) {
            barrier_store<BarrierStrategy::OwnerOnly>(
                thread, this, &ClassObject::constructor_thunk, thunk.extract());
            return Expected<ConstructorThunkLookup>::ok(
                ConstructorThunkLookup{thunk.extract(), lookup_cell});
        };

        TValue<String> new_name(vm->dunder_name(DunderName::New));
        AttributeReadDescriptor new_descriptor = resolve_attr_read_descriptor(
            thread, Value::from_oop(this), new_name);

        TValue<String> init_name(vm->dunder_name(DunderName::Init));
        AttributeReadDescriptor init_descriptor = resolve_attr_read_descriptor(
            thread, Value::from_oop(this), init_name);
        if(!new_descriptor.is_found() && !init_descriptor.is_found())
        {
            TValue<Function> thunk =
                CL_TRY(make_init_only_constructor_thunk_function(
                    thread, this, Optional<TValue<Function>>::none()));
            return cache_thunk(thunk);
        }
        if(new_descriptor.is_found() && !init_descriptor.is_found())
        {
            if(!new_descriptor.is_cacheable() ||
               new_descriptor.plan.kind ==
                   AttributeReadPlanKind::DataDescriptorGet ||
               new_descriptor.plan.kind ==
                   AttributeReadPlanKind::NonDataDescriptorGet)
            {
                return Expected<ConstructorThunkLookup>::ok(
                    ConstructorThunkLookup{nullptr, nullptr});
            }

            Value new_value =
                load_attr_from_plan(Value::from_oop(this), new_descriptor.plan);
            if(!has_native_layout<Function>(new_value))
            {
                return Expected<ConstructorThunkLookup>::ok(
                    ConstructorThunkLookup{nullptr, nullptr});
            }

            TValue<Function> thunk =
                CL_TRY(make_new_only_constructor_thunk_function(
                    thread, this,
                    TValue<Function>::from_value_assumed(new_value)));
            return cache_thunk(thunk);
        }
        if(new_descriptor.is_found())
        {
            if((instance_native_layout_id() == NativeLayoutId::OSError ||
                instance_native_layout_id() == NativeLayoutId::Property ||
                instance_native_layout_id() == NativeLayoutId::IOBase ||
                instance_native_layout_id() == NativeLayoutId::RawIOBase ||
                instance_native_layout_id() ==
                    NativeLayoutId::BufferedIOBase) &&
               new_descriptor.is_cacheable() &&
               init_descriptor.is_cacheable() &&
               new_descriptor.plan.kind !=
                   AttributeReadPlanKind::DataDescriptorGet &&
               new_descriptor.plan.kind !=
                   AttributeReadPlanKind::NonDataDescriptorGet &&
               init_descriptor.plan.kind !=
                   AttributeReadPlanKind::DataDescriptorGet &&
               init_descriptor.plan.kind !=
                   AttributeReadPlanKind::NonDataDescriptorGet)
            {
                Value new_value = load_attr_from_plan(Value::from_oop(this),
                                                      new_descriptor.plan);
                Value init_value = load_attr_from_plan(Value::from_oop(this),
                                                       init_descriptor.plan);
                NativeLayoutId constructor_layout = instance_native_layout_id();
                if(constructor_layout != NativeLayoutId::OSError &&
                   constructor_layout != NativeLayoutId::Property)
                {
                    constructor_layout = NativeLayoutId::IOBase;
                }
                Value builtin_new =
                    thread->class_for_native_layout(constructor_layout)
                        ->get_own_property(new_name);
                if(new_value == builtin_new &&
                   has_native_layout<Function>(init_value))
                {
                    TValue<Function> thunk = CL_TRY(
                        constructor_layout == NativeLayoutId::OSError
                            ? make_os_error_constructor_thunk_function(
                                  thread, vm, this,
                                  TValue<Function>::from_value_assumed(
                                      init_value))
                            : make_allocating_constructor_thunk_function(
                                  thread, vm, this,
                                  TValue<Function>::from_value_assumed(
                                      init_value),
                                  constructor_layout == NativeLayoutId::Property
                                      ? allocate_property
                                      : allocate_io_base));
                    return cache_thunk(thunk);
                }
            }
            return Expected<ConstructorThunkLookup>::ok(
                ConstructorThunkLookup{nullptr, nullptr});
        }

        if(!init_descriptor.is_cacheable() ||
           init_descriptor.plan.kind ==
               AttributeReadPlanKind::DataDescriptorGet ||
           init_descriptor.plan.kind ==
               AttributeReadPlanKind::NonDataDescriptorGet)
        {
            return Expected<ConstructorThunkLookup>::ok(
                ConstructorThunkLookup{nullptr, nullptr});
        }

        Value init_value =
            load_attr_from_plan(Value::from_oop(this), init_descriptor.plan);
        if(!has_native_layout<Function>(init_value))
        {
            return Expected<ConstructorThunkLookup>::ok(
                ConstructorThunkLookup{nullptr, nullptr});
        }

        TValue<Function> thunk =
            CL_TRY(make_init_only_constructor_thunk_function(
                thread, this,
                Optional<TValue<Function>>::some(
                    TValue<Function>::from_value_assumed(init_value))));
        return cache_thunk(thunk);
    }

    Value ClassObject::make_bases_tuple(ThreadState *thread,
                                        ClassObject *single_base) const
    {
        assert(single_base != nullptr);
        Tuple *bases = thread->make_object_raw<Tuple>(1);
        bases->initialize_item_unchecked(thread, 0,
                                         Value::from_oop(single_base));
        return Value::from_oop(bases);
    }

}  // namespace cl
