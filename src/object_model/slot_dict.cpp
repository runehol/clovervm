#include "object_model/slot_dict.h"
#include "memory/root.h"

#include "builtin_types/list.h"
#include "builtin_types/str.h"
#include "builtin_types/string_builder.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/native_function.h"
#include "object_model/shape.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <iterator>

namespace cl
{
    SlotDict::SlotDict(ClassObject *cls, Object *_target)
        : Object(cls, native_layout), target(_target)
    {
        assert(_target != nullptr);
        assert(_target->get_shape() != nullptr);
    }

    BuiltinClassDefinition make_slotdict_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::SlotDict};
        ClassObject *cls = ClassObject::make_builtin_class<SlotDict>(
            vm, vm->get_or_create_interned_string_value(L"slotdict"), 0,
            nullptr, 0, vm->object_class(), SubclassPolicy::Disallowed);
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Internal);
    }

    static Value native_slotdict_repr(ThreadState *thread, Value self)
    {
        if(!has_native_layout<SlotDict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"slotdict.__repr__ expects a slotdict receiver");
        }

        StackRoot<TValue<SlotDict>> owner(
            thread, TValue<SlotDict>::from_value_assumed(self));
        SlotDict *dict = owner.extract();
        StringBuilder builder;
        builder.append_char(L'{');
        bool first = true;
        for(uint32_t idx = 0;
            idx < dict->get_target()->get_shape()->present_count(); ++idx)
        {
            SlotDict::EntryView entry;
            if(!dict->entry_at(idx, entry))
                continue;
            if(!first)
            {
                builder.append_c_str(L", ");
            }
            first = false;
            StackRoot<> value(thread, entry.value);
            CL_PROPAGATE_EXCEPTION(builder.append_repr(thread, entry.key));
            builder.append_c_str(L": ");
            Value current = value.value();
            if(current == owner.raw_value())
            {
                builder.append_c_str(L"{...}");
            }
            else
            {
                CL_PROPAGATE_EXCEPTION(builder.append_repr(thread, current));
            }
            dict = owner.extract();
        }
        builder.append_char(L'}');
        return builder.finish(thread);
    }

    static Value native_slotdict_len(ThreadState *thread, Value self)
    {
        if(!has_native_layout<SlotDict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"slotdict.__len__ expects a slotdict receiver");
        }

        return Value::from_smi(
            static_cast<int64_t>(self.get_ptr<SlotDict>()->size()));
    }

    [[nodiscard]] static Value native_slotdict_keys(ThreadState *thread,
                                                    Value self)
    {
        if(!has_native_layout<SlotDict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"slotdict.keys expects a slotdict receiver");
        }

        StackRoot<TValue<List>> keys(thread, make_object_value<List>());
        for(SlotDict::EntryView entry: *self.get_ptr<SlotDict>())
        {
            keys.value().extract()->append(thread, entry.key);
        }
        return keys.value().raw_value();
    }

    static Value native_slotdict_getitem(ThreadState *thread, Value self,
                                         Value key)
    {
        if(!has_native_layout<SlotDict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"slotdict.__getitem__ expects a slotdict receiver");
        }

        return self.get_ptr<SlotDict>()->get_item(thread, key);
    }

    static Value native_slotdict_setitem(ThreadState *thread, Value self,
                                         Value key, Value value)
    {
        if(!has_native_layout<SlotDict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"slotdict.__setitem__ expects a slotdict receiver");
        }

        return self.get_ptr<SlotDict>()->set_item(thread, key, value);
    }

    static Value native_slotdict_delitem(ThreadState *thread, Value self,
                                         Value key)
    {
        if(!has_native_layout<SlotDict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"slotdict.__delitem__ expects a slotdict receiver");
        }

        return self.get_ptr<SlotDict>()->del_item(thread, key);
    }

    void install_slotdict_class_methods(VirtualMachine *vm)
    {
        BuiltinIntrinsicMethod methods[] = {
            builtin_intrinsic_method(L"__str__", native_slotdict_repr,
                                     L"Return str(self)."),
            builtin_intrinsic_method(L"__repr__", native_slotdict_repr,
                                     L"Return repr(self)."),
            builtin_intrinsic_method(L"__len__", native_slotdict_len,
                                     L"Return len(self)."),
            builtin_intrinsic_method(L"keys", native_slotdict_keys,
                                     L"Return a list snapshot of stored keys."),
            builtin_intrinsic_method(L"__getitem__", native_slotdict_getitem,
                                     L"Return self[key]."),
            builtin_intrinsic_method(L"__setitem__", native_slotdict_setitem,
                                     L"Set self[key] to value."),
            builtin_intrinsic_method(L"__delitem__", native_slotdict_delitem,
                                     L"Delete self[key]."),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->slotdict_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");
    }

    bool SlotDict::key_is_string(Value key)
    {
        return has_native_layout<String>(key);
    }

    Value SlotDict::key_type_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"slotdict keys must be strings");
    }

    bool SlotDict::entry_at(uint32_t idx, EntryView &entry) const
    {
        AttributeMappingEntry attr_entry;
        if(!own_attribute_mapping_entry_at(get_target(), idx, attr_entry))
        {
            return false;
        }

        entry = EntryView{attr_entry.key, attr_entry.value};
        return true;
    }

    Value SlotDict::get_item(ThreadState *thread, Value key) const
    {
        if(!key_is_string(key))
        {
            return key_type_error(thread);
        }
        TValue<String> name = TValue<String>::from_value_assumed(key);

        return load_own_attribute_mapping_entry(thread, get_target(), name);
    }

    Value SlotDict::set_item(ThreadState *thread, Value key, Value value)
    {
        value.assert_not_vm_sentinel();
        if(!key_is_string(key))
        {
            return key_type_error(thread);
        }
        TValue<String> name = TValue<String>::from_value_assumed(key);

        Object *object = get_target();
        AttributeWriteDescriptor descriptor =
            object->lookup_own_attribute_write_descriptor(name);
        if(descriptor.is_found())
        {
            if(CL_TRY(store_attr_from_plan(thread, Value::from_oop(object),
                                           descriptor.plan, value)))
            {
                return Value::None();
            }
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"slotdict target does not allow attribute updates");
        }
        if(descriptor.status == AttributeWriteStatus::NotFound)
        {
            if(object->add_own_property(thread, name, value))
            {
                return Value::None();
            }
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"slotdict target does not allow attribute updates");
        }
        if(descriptor.status == AttributeWriteStatus::ReadOnly)
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"cannot assign to read-only slotdict entry");
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"slotdict target does not allow attribute updates");
    }

    Value SlotDict::del_item(ThreadState *thread, Value key)
    {
        if(!key_is_string(key))
        {
            return key_type_error(thread);
        }
        TValue<String> name = TValue<String>::from_value_assumed(key);

        Object *object = get_target();
        AttributeDeleteDescriptor descriptor =
            object->lookup_own_attribute_delete_descriptor(thread, name);
        if(descriptor.is_found())
        {
            delete_attr_from_plan(thread, Value::from_oop(object),
                                  descriptor.plan);
            return Value::None();
        }
        if(descriptor.status == AttributeDeleteStatus::NotFound)
        {
            return thread->set_pending_builtin_exception_none(L"KeyError");
        }
        if(descriptor.status == AttributeDeleteStatus::ReadOnly)
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"cannot delete read-only slotdict entry");
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"slotdict target does not allow attribute updates");
    }

    bool SlotDict::contains(Value key) const
    {
        if(!key_is_string(key))
        {
            return false;
        }
        TValue<String> name = TValue<String>::from_value_assumed(key);

        Shape *shape = get_target()->get_shape();
        int32_t descriptor_idx = shape->lookup_descriptor_index(name);
        if(descriptor_idx < 0)
        {
            return false;
        }
        AttributeMappingEntry entry;
        return own_attribute_mapping_entry_at(
            get_target(), static_cast<uint32_t>(descriptor_idx), entry);
    }

    size_t SlotDict::size() const
    {
        return count_own_attribute_mapping_entries(get_target());
    }

    SlotDict::Iterator::Iterator(const SlotDict *_dict, uint32_t _idx)
        : dict(_dict), idx(_idx)
    {
        skip_hidden_entries();
    }

    SlotDict::EntryView SlotDict::Iterator::operator*() const
    {
        EntryView entry;
        bool found = dict->entry_at(idx, entry);
        assert(found);
        (void)found;
        return entry;
    }

    SlotDict::Iterator &SlotDict::Iterator::operator++()
    {
        uint32_t present_count =
            dict->get_target()->get_shape()->present_count();
        if(idx < present_count)
        {
            ++idx;
            skip_hidden_entries();
        }
        return *this;
    }

    bool SlotDict::Iterator::operator==(const Iterator &other) const
    {
        return dict == other.dict && idx == other.idx;
    }

    bool SlotDict::Iterator::operator!=(const Iterator &other) const
    {
        return !(*this == other);
    }

    void SlotDict::Iterator::skip_hidden_entries()
    {
        EntryView entry;
        uint32_t present_count =
            dict->get_target()->get_shape()->present_count();
        while(idx < present_count && !dict->entry_at(idx, entry))
        {
            ++idx;
        }
    }

    SlotDict::Iterator SlotDict::begin() const { return Iterator(this, 0); }

    SlotDict::Iterator SlotDict::end() const
    {
        return Iterator(this, get_target()->get_shape()->present_count());
    }

}  // namespace cl
