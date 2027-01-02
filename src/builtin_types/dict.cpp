#include "builtin_types/dict.h"
#include "builtin_types/dict_view.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/string_builder.h"
#include "builtin_types/tuple.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/property_storage.h"
#include "object_model/shape.h"
#include "runtime/exception_object.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <cassert>
#include <iterator>

namespace cl
{

    static TValue<SMI> string_keyed_hash(ThreadState *thread,
                                         TValue<String> key)
    {
        assert(is_exact_string(thread, key.raw_value()));
        return string_hash_normalized(key);
    }

    static bool string_keyed_equal(ThreadState *thread, TValue<String> a,
                                   TValue<String> b)
    {
        assert(is_exact_string(thread, a.raw_value()));
        assert(is_exact_string(thread, b.raw_value()));
        return string_eq(a, b);
    }

    static bool is_exact_dict_string_key_shape(ThreadState *thread,
                                               const Dict *dict)
    {
        return dict->get_shape() == thread->get_exact_dict_string_key_shape();
    }

    Dict::Dict(ClassObject *cls, ThreadState *thread)
        : Object(cls, native_layout),
          backing(thread->make_internal_raw<DictBacking>(min_table_size)),
          buckets_offset(backing->buckets_offset()),
          hash_mask(min_table_size - 1), n_valid_entries(0),
          table_generation_(TValue<SMI>::from_smi(0))
    {
    }

    Dict::Dict(ClassObject *cls, ThreadState *thread, const Dict &other)
        : Dict(cls, thread)
    {
        if(!is_exact_dict_string_key_shape(thread, &other))
        {
            promote_to_general_shape(thread);
        }
        for(const Entry &e:
            std::span(other.entries(), other.entry_storage_size()))
        {
            if(e.valid())
            {
                copy_stored_entry(thread, e.key, e.value, e.hash);
            }
        }
    }

    TrustedDictBytecodeAccess::StringKeyedSetDefaultResult
    TrustedDictBytecodeAccess::try_string_keyed_setdefault(ThreadState *thread,
                                                           Dict *dict,
                                                           Value key,
                                                           Value default_value)
    {
        key.assert_not_vm_sentinel();
        default_value.assert_not_vm_sentinel();
        assert(is_exact_dict_string_key_shape(thread, dict));
        if(!is_exact_string(thread, key))
        {
            dict->promote_to_general_shape(thread);
            return {false, Value::None()};
        }

        TValue<String> string_key = TValue<String>::from_value_unchecked(key);
        return {true,
                dict->string_keyed_setdefault(thread, string_key, default_value)
                    .value};
    }

    TrustedDictBytecodeAccess::StringKeyedPopResult
    TrustedDictBytecodeAccess::try_string_keyed_pop(ThreadState *thread,
                                                    Dict *dict, Value key)
    {
        key.assert_not_vm_sentinel();
        assert(is_exact_dict_string_key_shape(thread, dict));
        if(!is_exact_string(thread, key))
        {
            dict->promote_to_general_shape(thread);
            return {PopGeneral, Value::None()};
        }

        int32_t *entry =
            dict->find_entry(thread, TValue<String>::from_value_unchecked(key));
        int32_t entry_idx = *entry;
        if(entry_idx < 0)
        {
            return {PopStringMiss, Value::None()};
        }

        assert(static_cast<size_t>(entry_idx) < dict->backing->size());
        auto &stored = dict->entries()[entry_idx];
        assert(stored.valid());
        StackRoot<Value> result(thread, stored.value);
        stored.invalidate();
        *entry = Dict::tombstone;
        --dict->n_valid_entries;
        return {PopStringHit, result.value()};
    }

    BuiltinClassDefinition make_dict_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::Dict};
        ClassObject *cls = ClassObject::make_builtin_class<Dict>(
            vm, vm->get_or_create_interned_string_value(L"dict"), 0, nullptr, 0,
            vm->object_class(), SubclassPolicy::Allowed);
        Shape *string_key_shape = cls->get_instance_root_shape();
        Shape *general_shape =
            string_key_shape->clone_with_flags(string_key_shape->flags());
        vm->install_exact_dict_shapes(cls, string_key_shape, general_shape);
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    [[nodiscard]] static Value native_dict_new(ThreadState *thread,
                                               Value cls_value)
    {
        TValue<ClassObject> cls =
            CL_TRY(TValue<ClassObject>::from_value_or_raise(
                thread, cls_value, L"TypeError",
                L"dict.__new__ expects a dict subclass"));
        if(!is_subclass_of(cls.extract(),
                           thread->get_machine()->dict_class()) ||
           cls.extract()->instance_native_layout_id() != NativeLayoutId::Dict)
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"dict.__new__ expects a dict subclass");
        }
        Shape *root = cls.extract()->get_instance_root_shape();
        assert(root != nullptr);
        assert(cls.extract()->get_instance_inline_slot_capacity() ==
               root->get_inline_slot_capacity());
        assert(native_inline_slot_capacity_is_valid(
            NativeLayoutId::Dict, root->get_inline_slot_capacity()));
        (void)root;
        return thread->make_internal_value<Dict>(cls.extract(), thread)
            .raw_value();
    }

    static Value native_dict_repr(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Dict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"dict.__repr__ expects a dict receiver");
        }

        StackRoot<TValue<Dict>> owner(thread,
                                      TValue<Dict>::from_value_assumed(self));
        Dict *dict = owner.extract();
        StringBuilder builder;
        builder.append_char(L'{');
        bool first = true;
        for(size_t idx = 0; idx < dict->entry_storage_size(); ++idx)
        {
            Dict::EntryView entry;
            if(!dict->entry_at(idx, entry))
                continue;
            if(!first)
            {
                builder.append_c_str(L", ");
            }
            first = false;
            // The key's repr can replace or remove this entry.
            StackRoot<> value(thread, entry.value);
            CL_PROPAGATE_EXCEPTION(builder.append_repr(thread, entry.key));
            builder.append_c_str(L": ");
            CL_PROPAGATE_EXCEPTION(builder.append_repr(thread, value.value()));
            dict = owner.extract();
        }
        builder.append_char(L'}');
        return builder.finish(thread);
    }

    static Value native_dict_len(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Dict>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"dict.__len__ expects a dict receiver");
        }

        return Value::from_smi(
            static_cast<int64_t>(self.get_ptr<Dict>()->size()));
    }

    [[nodiscard]] static Value native_dict_iter(ThreadState *thread, Value self)
    {
        TValue<Dict> dict = CL_TRY(TValue<Dict>::from_value_or_raise(
            thread, self, L"TypeError",
            L"dict.__iter__ expects a dict receiver"));
        return make_object_value<DictKeyIterator>(dict).raw_value();
    }

    static Value require_dict_receiver(ThreadState *thread, Value self,
                                       const wchar_t *method_name)
    {
        if(!has_native_layout<Dict>(self))
        {
            std::wstring message = L"dict.";
            message += method_name;
            message += L" expects a dict receiver";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        return Value::None();
    }

    static Value native_dict_clear(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_dict_receiver(thread, self, L"clear"));
        self.get_ptr<Dict>()->clear();
        return Value::None();
    }

    static Value native_dict_copy(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_dict_receiver(thread, self, L"copy"));
        return self.get_ptr<Dict>()->copy(thread).raw_value();
    }

    static Value trusted_dict_getitem_str_handler(ThreadState *thread,
                                                  Value self, Value key)
    {
        return CL_TRY(self.get_ptr<Dict>()->get_item_for_str(
            thread, TValue<String>::from_value_unchecked(key)));
    }

    static Value trusted_dict_setitem_str_handler(ThreadState *thread,
                                                  Value self, Value key,
                                                  Value value)
    {
        auto *dict = self.get_ptr<Dict>();
        assert(is_exact_dict_string_key_shape(thread, dict));
        dict->string_keyed_insert(
            thread, TValue<String>::from_value_unchecked(key), value);
        return Value::None();
    }

    static Value trusted_dict_delitem_str_handler(ThreadState *thread,
                                                  Value self, Value key)
    {
        CL_TRY(self.get_ptr<Dict>()->del_item_for_str(
            thread, TValue<String>::from_value_unchecked(key)));
        return Value::None();
    }

    static Value trusted_dict_contains_str_handler(ThreadState *thread,
                                                   Value self, Value key)
    {
        return CL_TRY(self.get_ptr<Dict>()->contains_for_str(
                   thread, TValue<String>::from_value_unchecked(key)))
                   ? Value::True()
                   : Value::False();
    }

    static bool trusted_dict_str_key_shapes_match(VirtualMachine *vm,
                                                  ShapeKey container_key,
                                                  ShapeKey key_key)
    {
        return container_key ==
                   ShapeKey::from_shape(vm->exact_dict_string_key_shape()) &&
               key_key == ShapeKey::from_shape(vm->str_instance_root_shape());
    }

    static TrustedResolution resolve_trusted_dict_getitem_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(trusted_dict_str_key_shapes_match(vm, container_key, key_key))
        {
            return TrustedHandlerDefinition<
                trusted_dict_getitem_str_handler,
                TrustedHandlerEffects::MayRaise>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static TrustedResolution resolve_trusted_dict_contains_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(trusted_dict_str_key_shapes_match(vm, container_key, key_key))
        {
            return TrustedHandlerDefinition<
                trusted_dict_contains_str_handler,
                TrustedHandlerEffects::None>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static TrustedResolution resolve_trusted_dict_setitem_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Ternary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(trusted_dict_str_key_shapes_match(vm, container_key, key_key))
        {
            return TrustedHandlerDefinition<
                trusted_dict_setitem_str_handler,
                TrustedHandlerEffects::MutateExistingObjects |
                    TrustedHandlerEffects::Allocate>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static TrustedResolution resolve_trusted_dict_delitem_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(trusted_dict_str_key_shapes_match(vm, container_key, key_key))
        {
            return TrustedHandlerDefinition<
                trusted_dict_delitem_str_handler,
                TrustedHandlerEffects::MayRaise |
                    TrustedHandlerEffects::MutateExistingObjects>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static Value native_dict_keys(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_dict_receiver(thread, self, L"keys"));
        return self.get_ptr<Dict>()->keys();
    }

    static Value native_dict_values(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_dict_receiver(thread, self, L"values"));
        return self.get_ptr<Dict>()->values();
    }

    static Value native_dict_items(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_dict_receiver(thread, self, L"items"));
        return self.get_ptr<Dict>()->items();
    }

    static Value native_dict_popitem(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_dict_receiver(thread, self, L"popitem"));
        return self.get_ptr<Dict>()->popitem(thread);
    }

    static Value native_dict_update(ThreadState *thread, Value self,
                                    Value other)
    {
        CL_PROPAGATE_EXCEPTION(require_dict_receiver(thread, self, L"update"));
        if(other == Value::None())
        {
            return Value::None();
        }
        if(!has_native_layout<Dict>(other))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"dict.update expects a dict argument");
        }

        CL_TRY(self.get_ptr<Dict>()->update_from_dict(thread,
                                                      other.get_ptr<Dict>()));
        return Value::None();
    }

    static Value native_dict_fromkeys(ThreadState *thread, Value keys,
                                      Value value)
    {
        if(has_native_layout<Tuple>(keys))
        {
            Tuple *tuple = keys.get_ptr<Tuple>();
            return Dict::from_tuple_keys(thread, tuple, value);
        }
        if(has_native_layout<List>(keys))
        {
            List *list = keys.get_ptr<List>();
            return Dict::from_list_keys(thread, list, value);
        }

        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.fromkeys expects a tuple or list");
    }

    static TValue<Tuple> make_single_default(VirtualMachine *vm, Value value)
    {
        TValue<Tuple> defaults =
            vm->get_default_thread()->make_object_value<Tuple>(1);
        defaults.extract()->initialize_item_unchecked(vm->get_default_thread(),
                                                      0, value);
        return defaults;
    }

    enum class DictReadKind
    {
        GetItem,
        Get,
        Contains,
    };

    enum class DictInsertKind
    {
        SetItem,
        SetDefault,
    };

    enum class DictDeleteKind
    {
        DelItem,
        Pop,
    };

    static Value dict_getitem_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.__getitem__ expects a dict receiver");
    }

    static Value dict_get_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.get expects a dict receiver");
    }

    static Value dict_contains_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.__contains__ expects a dict receiver");
    }

    static Value dict_setitem_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.__setitem__ expects a dict receiver");
    }

    static Value dict_setdefault_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.setdefault expects a dict receiver");
    }

    static Value dict_delitem_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.__delitem__ expects a dict receiver");
    }

    static Value dict_pop_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.pop expects a dict receiver");
    }

    [[nodiscard]] static Value dict_missing_key_error(ThreadState *thread,
                                                      Value key)
    {
        StackRoot<Value> live_key(thread, key);
        return thread->set_pending_exception_object(
            make_exception_object_with_arg(
                thread,
                TValue<ClassObject>::from_oop(
                    thread->class_for_builtin_name(L"KeyError")),
                live_key.value()));
    }

    static Expected<void> emit_native_error(CodeObjectBuilder &code,
                                            uint32_t target_idx)
    {
        CL_TRY(
            code.emit_call_intrinsic(0, Bytecode::CallIntrinsic0, target_idx));
        CL_TRY(code.emit_return_or_raise_exception(0));
        return Expected<void>::ok();
    }

    static Value dict_method_missing_key_error(ThreadState *thread, Value,
                                               Value key)
    {
        return dict_missing_key_error(thread, key);
    }

    static Expected<void> emit_missing_key_error(CodeObjectBuilder &code,
                                                 uint32_t target_idx)
    {
        CL_TRY(
            code.emit_call_intrinsic(0, Bytecode::CallIntrinsic2, target_idx));
        CL_TRY(code.emit_return_or_raise_exception(0));
        return Expected<void>::ok();
    }

    static Value dict_equal_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.__eq__ expects a dict receiver");
    }

    static Value dict_not_equal_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"dict.__ne__ expects a dict receiver");
    }

    static Value dict_sizes_match(ThreadState *, Value self, Value other)
    {
        assert(has_native_layout<Dict>(self) && has_native_layout<Dict>(other));
        return self.get_ptr<Dict>()->size() == other.get_ptr<Dict>()->size()
                   ? Value::True()
                   : Value::False();
    }

    static TValue<Function> make_generated_dict_method(
        VirtualMachine *vm, TValue<CodeObject> code,
        Optional<TValue<Tuple>> defaults = Optional<TValue<Tuple>>::none())
    {
        return vm->make_immortal_object_value<Function>(
            code, Optional<TValue<String>>::none(), defaults,
            Optional<TValue<Tuple>>::none(),
            NativeFunctionMetadata::for_builtin_method(
                vm, *vm->dict_class(), code.extract()->name.value()));
    }

    static Expected<TValue<Function>>
    make_dict_equal_function(VirtualMachine *vm, TValue<String> name)
    {
        Scope *scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(), scope,
                               name);
        code.configure_positional_function(2);
        code.function_signature().n_pos_or_kw_parameters = 0;
        uint32_t dict_class =
            CL_TRY(code.allocate_constant(Value::from_oop(vm->dict_class())));
        uint32_t not_implemented =
            CL_TRY(code.allocate_constant(Value::NotImplemented()));
        NativeFunctionTarget receiver_error;
        receiver_error.fixed0 = dict_equal_receiver_error;
        uint32_t receiver_error_idx =
            CL_TRY(code.add_native_function_target(receiver_error));
        NativeFunctionTarget size_target;
        size_target.fixed2 = dict_sizes_match;
        uint32_t size_idx =
            CL_TRY(code.add_native_function_target(size_target));
        {
            CodeObjectBuilder::TemporaryReg temps(code, 10);
            RegisterIndex index = temps[0];
            RegisterIndex entry = temps[1];  // key, value, stored hash
            RegisterIndex value = temps[2];
            RegisterIndex hash = temps[3];
            RegisterIndex generation = temps[4];
            RegisterIndex hash_idx = temps[5];
            RegisterIndex probe_result = temps[6];
            RegisterIndex candidate_key = temps[7];
            RegisterIndex equal = temps[8];
            RegisterIndex right_value = temps[9];
            JumpTarget receiver_ok(&code), unsupported(&code), loop(&code),
                restart(&code), probe(&code), advance(&code), hit(&code),
                false_result(&code), true_result(&code);
            CL_TRY(code.emit_ldar(0, parameter_register(0)));
            CL_TRY(code.emit_is_instance_of_known_class(0, dict_class));
            CL_TRY(code.emit_jump_if_true(0, receiver_ok));
            CL_TRY(emit_native_error(code, receiver_error_idx));
            CL_TRY(receiver_ok.resolve());
            CL_TRY(code.emit_ldar(0, parameter_register(1)));
            CL_TRY(code.emit_is_instance_of_known_class(0, dict_class));
            CL_TRY(code.emit_jump_if_false(0, unsupported));
            CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic2,
                                            size_idx));
            CL_TRY(code.emit_jump_if_false(0, false_result));
            CL_TRY(code.emit_lda_smi(0, 0));
            CL_TRY(code.emit_star(0, index));
            CL_TRY(loop.resolve());
            // Each step re-reads storage after callbacks. Frame slots keep the
            // current key and both values alive through key/value comparisons.
            CL_TRY(code.emit_dict_next_entry(0, parameter_register(0), index,
                                             entry));
            CL_TRY(code.emit_jump_if_false(0, true_result));
            CL_TRY(restart.resolve());
            CL_TRY(code.emit_ldar(0, hash));
            CL_TRY(code.emit_dict_probe_start(0, parameter_register(1),
                                              generation, hash_idx));
            CL_TRY(probe.resolve());
            CL_TRY(code.emit_ldar(0, hash));
            CL_TRY(code.emit_dict_probe_for_lookup(0, parameter_register(1),
                                                   hash_idx));
            CL_TRY(code.emit_jump_if_equal_smi(
                0, TrustedDictBytecodeAccess::ProbeMiss, false_result));
            CL_TRY(code.emit_jump_if_equal_smi(
                0, TrustedDictBytecodeAccess::ProbeContinue, advance));
            CL_TRY(code.emit_star(0, probe_result));
            CL_TRY(code.emit_dict_entry_key(0, parameter_register(1)));
            CL_TRY(code.emit_star(0, candidate_key));
            CL_TRY(code.emit_ldar(0, entry));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs, candidate_key));
            CL_TRY(code.emit_jump_if_true(0, hit));
            CL_TRY(code.emit_ldar(0, entry));
            CL_TRY(
                code.emit_operator_reg(0, Bytecode::TestEqual, candidate_key));
            CL_TRY(code.emit_to_bool(0));
            CL_TRY(code.emit_star(0, equal));
            CL_TRY(code.emit_dict_entry_still_matches(
                0, parameter_register(1), generation, hash_idx, probe_result,
                candidate_key));
            CL_TRY(code.emit_loop_jump_if_false(0, restart));
            CL_TRY(code.emit_ldar(0, equal));
            CL_TRY(code.emit_jump_if_true(0, hit));
            CL_TRY(advance.resolve());
            CL_TRY(code.emit_ldar(0, hash_idx));
            CL_TRY(code.emit_dict_probe_advance(0, parameter_register(1)));
            CL_TRY(code.emit_star(0, hash_idx));
            // Bounded probe steps use ordinary jumps. Poll on mutation
            // restarts and when advancing to the next dictionary entry.
            CL_TRY(code.emit_jump(0, probe));
            CL_TRY(hit.resolve());
            CL_TRY(code.emit_ldar(0, probe_result));
            CL_TRY(code.emit_dict_entry_value(0, parameter_register(1)));
            CL_TRY(code.emit_star(0, right_value));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs, value));
            CL_TRY(code.emit_loop_jump_if_true(0, loop));
            CL_TRY(code.emit_ldar(0, right_value));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestEqual, value));
            CL_TRY(code.emit_to_bool(0));
            CL_TRY(code.emit_jump_if_false(0, false_result));
            CL_TRY(code.emit_loop_jump(0, loop));
            CL_TRY(true_result.resolve());
            CL_TRY(code.emit_lda_true(0));
            CL_TRY(code.emit_return(0));
            CL_TRY(false_result.resolve());
            CL_TRY(code.emit_lda_false(0));
            CL_TRY(code.emit_return(0));
            CL_TRY(unsupported.resolve());
            CL_TRY(code.emit_lda_constant(0, not_implemented));
            CL_TRY(code.emit_return(0));
        }
        TValue<CodeObject> object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(
            make_generated_dict_method(vm, object));
    }

    static Expected<TValue<Function>>
    make_dict_not_equal_function(VirtualMachine *vm, TValue<String> name,
                                 TValue<Function> equal)
    {
        Scope *scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(), scope,
                               name);
        code.configure_positional_function(2);
        code.function_signature().n_pos_or_kw_parameters = 0;
        uint32_t dict_class =
            CL_TRY(code.allocate_constant(Value::from_oop(vm->dict_class())));
        uint32_t equal_function =
            CL_TRY(code.allocate_constant(equal.raw_value()));
        uint32_t not_implemented =
            CL_TRY(code.allocate_constant(Value::NotImplemented()));
        NativeFunctionTarget receiver_error;
        receiver_error.fixed0 = dict_not_equal_receiver_error;
        uint32_t receiver_error_idx =
            CL_TRY(code.add_native_function_target(receiver_error));
        JumpTarget receiver_ok(&code);
        CL_TRY(code.emit_ldar(0, parameter_register(0)));
        CL_TRY(code.emit_is_instance_of_known_class(0, dict_class));
        CL_TRY(code.emit_jump_if_true(0, receiver_ok));
        CL_TRY(emit_native_error(code, receiver_error_idx));
        CL_TRY(receiver_ok.resolve());
        {
            CodeObjectBuilder::TemporaryReg args(code, 2);
            CL_TRY(code.emit_mov(0, args[0], parameter_register(0)));
            CL_TRY(code.emit_mov(0, args[1], parameter_register(1)));
            CL_TRY(code.emit_call_prepared(0, equal_function, args[0], 2));
        }
        // The equality result is a bool or NotImplemented. Check the singleton
        // with a separate temporary, then invert only the bool result.
        {
            CodeObjectBuilder::TemporaryReg result(code);
            CL_TRY(code.emit_star(0, result[0]));
            CL_TRY(code.emit_lda_constant(0, not_implemented));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs, result[0]));
            JumpTarget invert(&code);
            CL_TRY(code.emit_jump_if_false(0, invert));
            CL_TRY(code.emit_ldar(0, result[0]));
            CL_TRY(code.emit_return(0));
            CL_TRY(invert.resolve());
            CL_TRY(code.emit_ldar(0, result[0]));
            CL_TRY(code.emit_to_bool_not(0));
            CL_TRY(code.emit_return(0));
        }
        TValue<CodeObject> object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(
            make_generated_dict_method(vm, object));
    }

    static Expected<TValue<Function>> make_dict_read_function(
        VirtualMachine *vm, TValue<String> name, DictReadKind kind,
        ClassObject *type_error_class,
        TrustedHandlerResolver trusted_handler_resolver = nullptr)
    {
        IntrinsicFunction0 receiver_error_function;
        uint32_t n_parameters;
        switch(kind)
        {
            case DictReadKind::GetItem:
                receiver_error_function = dict_getitem_receiver_error;
                n_parameters = 2;
                break;
            case DictReadKind::Get:
                receiver_error_function = dict_get_receiver_error;
                n_parameters = 3;
                break;
            case DictReadKind::Contains:
                receiver_error_function = dict_contains_receiver_error;
                n_parameters = 2;
                break;
        }

        Scope *local_scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(),
                               local_scope, name);
        code.configure_positional_function(n_parameters);
        if(kind == DictReadKind::Get)
        {
            code.function_signature().first_default_slot = 2;
            code.function_signature().default_presence_mask = 1;
        }

        uint32_t dict_class_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(vm->dict_class())));
        uint32_t hash_name_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"__hash__")));
        uint32_t type_error_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(type_error_class)));
        uint32_t unhashable_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"object is unhashable")));
        NativeFunctionTarget receiver_error_target;
        receiver_error_target.fixed0 = receiver_error_function;
        uint32_t receiver_error_target_idx =
            CL_TRY(code.add_native_function_target(receiver_error_target));
        NativeFunctionTarget key_error_target;
        key_error_target.fixed2 = dict_method_missing_key_error;
        uint32_t key_error_target_idx =
            CL_TRY(code.add_native_function_target(key_error_target));

        {
            CodeObjectBuilder::TemporaryReg temporaries(code, 6);
            RegisterIndex hash_reg = temporaries[0];
            RegisterIndex generation_reg = temporaries[1];
            RegisterIndex hash_idx_reg = temporaries[2];
            RegisterIndex probe_result_reg = temporaries[3];
            RegisterIndex candidate_key_reg = temporaries[4];
            RegisterIndex equality_reg = temporaries[5];

            JumpTarget receiver_ok(&code);
            JumpTarget restart_probe(&code);
            JumpTarget probe_loop(&code);
            JumpTarget advance_probe(&code);
            JumpTarget general_hit(&code);
            JumpTarget miss(&code);

            CL_TRY(code.emit_ldar(0, parameter_register(0)));
            CL_TRY(code.emit_is_instance_of_known_class(0, dict_class_idx));
            CL_TRY(code.emit_jump_if_true(0, receiver_ok));
            CL_TRY(emit_native_error(code, receiver_error_target_idx));
            CL_TRY(receiver_ok.resolve());

            CL_TRY(
                code.emit_dict_promote_string_keyed(0, parameter_register(0)));
            {
                CodeObjectBuilder::TemporaryReg call_args(code);
                CL_TRY(code.emit_mov(0, call_args[0], parameter_register(1)));
                CL_TRY(code.emit_call_special_method(
                    0, call_args[0], hash_name_idx, 0, type_error_idx,
                    unhashable_idx));
            }
            CL_TRY(code.emit_unary_op(0, Bytecode::CanonicalizeHash));
            CL_TRY(code.emit_star(0, hash_reg));

            CL_TRY(restart_probe.resolve());
            CL_TRY(code.emit_ldar(0, hash_reg));
            CL_TRY(code.emit_dict_probe_start(0, parameter_register(0),
                                              generation_reg, hash_idx_reg));

            CL_TRY(probe_loop.resolve());
            CL_TRY(code.emit_ldar(0, hash_reg));
            CL_TRY(code.emit_dict_probe_for_lookup(0, parameter_register(0),
                                                   hash_idx_reg));
            CL_TRY(code.emit_jump_if_equal_smi(
                0, TrustedDictBytecodeAccess::ProbeMiss, miss));
            CL_TRY(code.emit_jump_if_equal_smi(
                0, TrustedDictBytecodeAccess::ProbeContinue, advance_probe));

            CL_TRY(code.emit_star(0, probe_result_reg));
            CL_TRY(code.emit_dict_entry_key(0, parameter_register(0)));
            CL_TRY(code.emit_star(0, candidate_key_reg));
            CL_TRY(code.emit_ldar(0, parameter_register(1)));
            CL_TRY(
                code.emit_operator_reg(0, Bytecode::TestIs, candidate_key_reg));
            CL_TRY(code.emit_jump_if_true(0, general_hit));

            CL_TRY(code.emit_ldar(0, parameter_register(1)));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestEqual,
                                          candidate_key_reg));
            CL_TRY(code.emit_to_bool(0));
            CL_TRY(code.emit_star(0, equality_reg));
            CL_TRY(code.emit_dict_entry_still_matches(
                0, parameter_register(0), generation_reg, hash_idx_reg,
                probe_result_reg, candidate_key_reg));
            CL_TRY(code.emit_loop_jump_if_false(0, restart_probe));
            CL_TRY(code.emit_ldar(0, equality_reg));
            CL_TRY(code.emit_jump_if_true(0, general_hit));

            CL_TRY(advance_probe.resolve());
            CL_TRY(code.emit_ldar(0, hash_idx_reg));
            CL_TRY(code.emit_dict_probe_advance(0, parameter_register(0)));
            CL_TRY(code.emit_star(0, hash_idx_reg));
            CL_TRY(code.emit_jump(0, probe_loop));

            CL_TRY(general_hit.resolve());
            if(kind == DictReadKind::Contains)
            {
                CL_TRY(code.emit_lda_true(0));
            }
            else
            {
                CL_TRY(code.emit_ldar(0, probe_result_reg));
                CL_TRY(code.emit_dict_entry_value(0, parameter_register(0)));
            }
            CL_TRY(code.emit_return(0));

            CL_TRY(miss.resolve());
            if(kind == DictReadKind::Contains)
            {
                CL_TRY(code.emit_lda_false(0));
                CL_TRY(code.emit_return(0));
            }
            else if(kind == DictReadKind::Get)
            {
                CL_TRY(code.emit_ldar(0, parameter_register(2)));
                CL_TRY(code.emit_return(0));
            }
            else
            {
                CL_TRY(emit_missing_key_error(code, key_error_target_idx));
            }
        }

        TValue<CodeObject> code_object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        code_object.extract()->trusted_handler_resolver =
            trusted_handler_resolver;
        Optional<TValue<Tuple>> defaults = Optional<TValue<Tuple>>::none();
        if(kind == DictReadKind::Get)
        {
            defaults = Optional<TValue<Tuple>>::some(
                make_single_default(vm, Value::None()));
        }
        return Expected<TValue<Function>>::ok(
            make_generated_dict_method(vm, code_object, defaults));
    }

    // Emits a restartable probe. The caller owns the found/missing actions.
    static Expected<void>
    emit_dict_insert_probe(CodeObjectBuilder &code, RegisterIndex receiver_reg,
                           RegisterIndex key_reg, RegisterIndex hash_reg,
                           RegisterIndex scratch_reg, JumpTarget &insert_new,
                           JumpTarget &hit)
    {
        RegisterIndex generation_reg = scratch_reg;
        RegisterIndex hash_idx_reg = scratch_reg - 1;
        RegisterIndex probe_result_reg = scratch_reg - 2;
        RegisterIndex candidate_key_reg = scratch_reg - 3;
        RegisterIndex equality_reg = scratch_reg - 4;
        RegisterIndex first_tombstone_idx_reg = scratch_reg - 5;
        JumpTarget restart_probe(&code), probe_loop(&code), tombstone(&code),
            record_tombstone(&code), advance_probe(&code), missing(&code),
            find_empty(&code), rehashed(&code);
        CL_TRY(restart_probe.resolve());
        CL_TRY(code.emit_lda_smi(0, -1));
        CL_TRY(code.emit_star(0, first_tombstone_idx_reg));
        CL_TRY(code.emit_ldar(0, hash_reg));
        CL_TRY(code.emit_dict_probe_start(0, receiver_reg, generation_reg,
                                          hash_idx_reg));

        CL_TRY(probe_loop.resolve());
        CL_TRY(code.emit_ldar(0, hash_reg));
        CL_TRY(code.emit_dict_probe_for_insert(0, receiver_reg, hash_idx_reg));
        CL_TRY(code.emit_jump_if_equal_smi(
            0, TrustedDictBytecodeAccess::InsertProbeEmpty, missing));
        CL_TRY(code.emit_jump_if_equal_smi(
            0, TrustedDictBytecodeAccess::InsertProbeTombstone, tombstone));
        CL_TRY(code.emit_jump_if_equal_smi(
            0, TrustedDictBytecodeAccess::InsertProbeHashMiss, advance_probe));

        CL_TRY(code.emit_star(0, probe_result_reg));
        CL_TRY(code.emit_dict_entry_key(0, receiver_reg));
        CL_TRY(code.emit_star(0, candidate_key_reg));
        CL_TRY(code.emit_ldar(0, key_reg));
        CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs, candidate_key_reg));
        CL_TRY(code.emit_jump_if_true(0, hit));

        CL_TRY(code.emit_ldar(0, key_reg));
        CL_TRY(
            code.emit_operator_reg(0, Bytecode::TestEqual, candidate_key_reg));
        CL_TRY(code.emit_to_bool(0));
        CL_TRY(code.emit_star(0, equality_reg));
        CL_TRY(code.emit_dict_entry_still_matches(
            0, receiver_reg, generation_reg, hash_idx_reg, probe_result_reg,
            candidate_key_reg));
        CL_TRY(code.emit_loop_jump_if_false(0, restart_probe));
        CL_TRY(code.emit_ldar(0, equality_reg));
        CL_TRY(code.emit_jump_if_true(0, hit));
        CL_TRY(code.emit_jump(0, advance_probe));

        CL_TRY(tombstone.resolve());
        CL_TRY(code.emit_ldar(0, first_tombstone_idx_reg));
        CL_TRY(code.emit_jump_if_equal_smi(0, -1, record_tombstone));
        CL_TRY(code.emit_jump(0, advance_probe));

        CL_TRY(record_tombstone.resolve());
        CL_TRY(code.emit_ldar(0, hash_idx_reg));
        CL_TRY(code.emit_star(0, first_tombstone_idx_reg));

        CL_TRY(advance_probe.resolve());
        CL_TRY(code.emit_ldar(0, hash_idx_reg));
        CL_TRY(code.emit_dict_probe_advance(0, receiver_reg));
        CL_TRY(code.emit_star(0, hash_idx_reg));
        CL_TRY(code.emit_jump(0, probe_loop));

        CL_TRY(missing.resolve());
        // Only absent keys may resize/compact storage. Preserve the proved
        // insertion slot unless growth changes the table generation.
        CL_TRY(code.emit_ldar(0, hash_idx_reg));
        CL_TRY(code.emit_star(0, candidate_key_reg));
        CL_TRY(code.emit_ldar(0, generation_reg));
        CL_TRY(code.emit_star(0, equality_reg));
        CL_TRY(code.emit_dict_resize_for_insert(0, receiver_reg));
        CL_TRY(code.emit_ldar(0, hash_reg));
        CL_TRY(code.emit_dict_probe_start(0, receiver_reg, generation_reg,
                                          hash_idx_reg));
        CL_TRY(code.emit_ldar(0, generation_reg));
        CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs, equality_reg));
        CL_TRY(code.emit_jump_if_false(0, rehashed));
        CL_TRY(code.emit_ldar(0, candidate_key_reg));
        CL_TRY(code.emit_star(0, hash_idx_reg));
        CL_TRY(code.emit_jump(0, insert_new));

        CL_TRY(rehashed.resolve());
        // Growth removed tombstones. Find an empty slot using stored hashes
        // without repeating user equality callbacks after absence was proved.
        CL_TRY(code.emit_lda_smi(0, -1));
        CL_TRY(code.emit_star(0, first_tombstone_idx_reg));
        CL_TRY(find_empty.resolve());
        CL_TRY(code.emit_ldar(0, hash_reg));
        CL_TRY(code.emit_dict_probe_for_insert(0, receiver_reg, hash_idx_reg));
        CL_TRY(code.emit_jump_if_equal_smi(
            0, TrustedDictBytecodeAccess::InsertProbeEmpty, insert_new));
        CL_TRY(code.emit_ldar(0, hash_idx_reg));
        CL_TRY(code.emit_dict_probe_advance(0, receiver_reg));
        CL_TRY(code.emit_star(0, hash_idx_reg));
        CL_TRY(code.emit_jump(0, find_empty));

        return Expected<void>::ok();
    }

    static Expected<TValue<Function>> make_dict_insert_function(
        VirtualMachine *vm, TValue<String> name, DictInsertKind kind,
        ClassObject *type_error_class,
        TrustedHandlerResolver trusted_handler_resolver = nullptr)
    {
        IntrinsicFunction0 receiver_error_function;
        switch(kind)
        {
            case DictInsertKind::SetItem:
                receiver_error_function = dict_setitem_receiver_error;
                break;
            case DictInsertKind::SetDefault:
                receiver_error_function = dict_setdefault_receiver_error;
                break;
        }

        Scope *local_scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(),
                               local_scope, name);
        code.configure_positional_function(3);
        if(kind == DictInsertKind::SetDefault)
        {
            code.function_signature().first_default_slot = 2;
            code.function_signature().default_presence_mask = 1;
        }

        uint32_t dict_class_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(vm->dict_class())));
        uint32_t hash_name_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"__hash__")));
        uint32_t type_error_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(type_error_class)));
        uint32_t unhashable_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"object is unhashable")));
        NativeFunctionTarget receiver_error_target;
        receiver_error_target.fixed0 = receiver_error_function;
        uint32_t receiver_error_target_idx =
            CL_TRY(code.add_native_function_target(receiver_error_target));

        {
            uint32_t temporary_count =
                kind == DictInsertKind::SetDefault ? 8 : 7;
            CodeObjectBuilder::TemporaryReg temporaries(code, temporary_count);
            RegisterIndex hash_reg = temporaries[0];
            RegisterIndex hash_idx_reg = temporaries[2];
            RegisterIndex probe_result_reg = temporaries[3];
            RegisterIndex first_tombstone_idx_reg = temporaries[6];
            RegisterIndex string_result_reg = kind == DictInsertKind::SetDefault
                                                  ? temporaries[7]
                                                  : temporaries[0];

            JumpTarget receiver_ok(&code);
            JumpTarget insert_new(&code);
            JumpTarget hit(&code);

            CL_TRY(code.emit_ldar(0, parameter_register(0)));
            CL_TRY(code.emit_is_instance_of_known_class(0, dict_class_idx));
            CL_TRY(code.emit_jump_if_true(0, receiver_ok));
            CL_TRY(emit_native_error(code, receiver_error_target_idx));
            CL_TRY(receiver_ok.resolve());

            if(kind == DictInsertKind::SetDefault)
            {
                JumpTarget general_path(&code);
                CL_TRY(code.emit_dict_try_string_keyed_setdefault(
                    0, parameter_register(0), parameter_register(1),
                    parameter_register(2), string_result_reg));
                CL_TRY(code.emit_jump_if_false(0, general_path));
                CL_TRY(code.emit_ldar(0, string_result_reg));
                CL_TRY(code.emit_return(0));
                CL_TRY(general_path.resolve());
            }
            else
            {
                CL_TRY(code.emit_dict_promote_string_keyed(
                    0, parameter_register(0)));
            }

            {
                CodeObjectBuilder::TemporaryReg call_args(code);
                CL_TRY(code.emit_mov(0, call_args[0], parameter_register(1)));
                CL_TRY(code.emit_call_special_method(
                    0, call_args[0], hash_name_idx, 0, type_error_idx,
                    unhashable_idx));
            }
            CL_TRY(code.emit_unary_op(0, Bytecode::CanonicalizeHash));
            CL_TRY(code.emit_star(0, hash_reg));

            CL_TRY(emit_dict_insert_probe(code, parameter_register(0),
                                          parameter_register(1), hash_reg,
                                          temporaries[1], insert_new, hit));

            CL_TRY(insert_new.resolve());
            CL_TRY(code.emit_dict_insert_new(
                0, parameter_register(0), hash_idx_reg, first_tombstone_idx_reg,
                hash_reg, parameter_register(1), parameter_register(2)));
            if(kind == DictInsertKind::SetDefault)
            {
                CL_TRY(code.emit_ldar(0, parameter_register(2)));
            }
            CL_TRY(code.emit_return(0));

            CL_TRY(hit.resolve());
            if(kind == DictInsertKind::SetItem)
            {
                CL_TRY(code.emit_dict_overwrite_entry(0, parameter_register(0),
                                                      probe_result_reg,
                                                      parameter_register(2)));
            }
            else
            {
                CL_TRY(code.emit_ldar(0, probe_result_reg));
                CL_TRY(code.emit_dict_entry_value(0, parameter_register(0)));
            }
            CL_TRY(code.emit_return(0));
        }

        TValue<CodeObject> code_object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        code_object.extract()->trusted_handler_resolver =
            trusted_handler_resolver;
        Optional<TValue<Tuple>> defaults = Optional<TValue<Tuple>>::none();
        if(kind == DictInsertKind::SetDefault)
        {
            defaults = Optional<TValue<Tuple>>::some(
                make_single_default(vm, Value::None()));
        }
        return Expected<TValue<Function>>::ok(
            make_generated_dict_method(vm, code_object, defaults));
    }

    static Expected<TValue<Function>> make_dict_delete_function(
        VirtualMachine *vm, TValue<String> name, DictDeleteKind kind,
        ClassObject *type_error_class, Value pop_missing_sentinel,
        TrustedHandlerResolver trusted_handler_resolver = nullptr)
    {
        IntrinsicFunction0 receiver_error_function =
            kind == DictDeleteKind::DelItem ? dict_delitem_receiver_error
                                            : dict_pop_receiver_error;
        Scope *local_scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(),
                               local_scope, name);
        code.configure_positional_function(kind == DictDeleteKind::DelItem ? 2
                                                                           : 3);
        if(kind == DictDeleteKind::Pop)
        {
            code.function_signature().first_default_slot = 2;
            code.function_signature().default_presence_mask = 1;
        }

        uint32_t dict_class_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(vm->dict_class())));
        uint32_t hash_name_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"__hash__")));
        uint32_t type_error_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(type_error_class)));
        uint32_t unhashable_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"object is unhashable")));
        uint32_t pop_missing_idx = 0;
        if(kind == DictDeleteKind::Pop)
        {
            pop_missing_idx =
                CL_TRY(code.allocate_constant(pop_missing_sentinel));
        }
        NativeFunctionTarget receiver_error_target;
        receiver_error_target.fixed0 = receiver_error_function;
        uint32_t receiver_error_target_idx =
            CL_TRY(code.add_native_function_target(receiver_error_target));
        NativeFunctionTarget key_error_target;
        key_error_target.fixed2 = dict_method_missing_key_error;
        uint32_t key_error_target_idx =
            CL_TRY(code.add_native_function_target(key_error_target));

        {
            uint32_t temporary_count = kind == DictDeleteKind::DelItem ? 6 : 8;
            CodeObjectBuilder::TemporaryReg temporaries(code, temporary_count);
            RegisterIndex hash_reg = temporaries[0];
            RegisterIndex generation_reg = temporaries[1];
            RegisterIndex hash_idx_reg = temporaries[2];
            RegisterIndex probe_result_reg = temporaries[3];
            RegisterIndex candidate_key_reg = temporaries[4];
            RegisterIndex equality_reg = temporaries[5];
            RegisterIndex pop_result_reg =
                kind == DictDeleteKind::Pop ? temporaries[6] : temporaries[0];
            RegisterIndex pop_missing_reg =
                kind == DictDeleteKind::Pop ? temporaries[7] : temporaries[0];

            JumpTarget receiver_ok(&code);
            JumpTarget restart_probe(&code);
            JumpTarget probe_loop(&code);
            JumpTarget advance_probe(&code);
            JumpTarget hit(&code);
            JumpTarget miss(&code);
            JumpTarget string_hit(&code);

            CL_TRY(code.emit_ldar(0, parameter_register(0)));
            CL_TRY(code.emit_is_instance_of_known_class(0, dict_class_idx));
            CL_TRY(code.emit_jump_if_true(0, receiver_ok));
            CL_TRY(emit_native_error(code, receiver_error_target_idx));
            CL_TRY(receiver_ok.resolve());

            if(kind == DictDeleteKind::Pop)
            {
                CL_TRY(code.emit_dict_try_string_keyed_pop(
                    0, parameter_register(0), parameter_register(1),
                    pop_result_reg));
                CL_TRY(code.emit_jump_if_equal_smi(
                    0, TrustedDictBytecodeAccess::PopStringHit, string_hit));
                CL_TRY(code.emit_jump_if_equal_smi(
                    0, TrustedDictBytecodeAccess::PopStringMiss, miss));
            }
            else
            {
                CL_TRY(code.emit_dict_promote_string_keyed(
                    0, parameter_register(0)));
            }

            {
                CodeObjectBuilder::TemporaryReg call_args(code);
                CL_TRY(code.emit_mov(0, call_args[0], parameter_register(1)));
                CL_TRY(code.emit_call_special_method(
                    0, call_args[0], hash_name_idx, 0, type_error_idx,
                    unhashable_idx));
            }
            CL_TRY(code.emit_unary_op(0, Bytecode::CanonicalizeHash));
            CL_TRY(code.emit_star(0, hash_reg));

            CL_TRY(restart_probe.resolve());
            CL_TRY(code.emit_ldar(0, hash_reg));
            CL_TRY(code.emit_dict_probe_start(0, parameter_register(0),
                                              generation_reg, hash_idx_reg));

            CL_TRY(probe_loop.resolve());
            CL_TRY(code.emit_ldar(0, hash_reg));
            CL_TRY(code.emit_dict_probe_for_lookup(0, parameter_register(0),
                                                   hash_idx_reg));
            CL_TRY(code.emit_jump_if_equal_smi(
                0, TrustedDictBytecodeAccess::ProbeMiss, miss));
            CL_TRY(code.emit_jump_if_equal_smi(
                0, TrustedDictBytecodeAccess::ProbeContinue, advance_probe));

            CL_TRY(code.emit_star(0, probe_result_reg));
            CL_TRY(code.emit_dict_entry_key(0, parameter_register(0)));
            CL_TRY(code.emit_star(0, candidate_key_reg));
            CL_TRY(code.emit_ldar(0, parameter_register(1)));
            CL_TRY(
                code.emit_operator_reg(0, Bytecode::TestIs, candidate_key_reg));
            CL_TRY(code.emit_jump_if_true(0, hit));

            CL_TRY(code.emit_ldar(0, parameter_register(1)));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestEqual,
                                          candidate_key_reg));
            CL_TRY(code.emit_to_bool(0));
            CL_TRY(code.emit_star(0, equality_reg));
            CL_TRY(code.emit_dict_entry_still_matches(
                0, parameter_register(0), generation_reg, hash_idx_reg,
                probe_result_reg, candidate_key_reg));
            CL_TRY(code.emit_loop_jump_if_false(0, restart_probe));
            CL_TRY(code.emit_ldar(0, equality_reg));
            CL_TRY(code.emit_jump_if_true(0, hit));

            CL_TRY(advance_probe.resolve());
            CL_TRY(code.emit_ldar(0, hash_idx_reg));
            CL_TRY(code.emit_dict_probe_advance(0, parameter_register(0)));
            CL_TRY(code.emit_star(0, hash_idx_reg));
            CL_TRY(code.emit_jump(0, probe_loop));

            CL_TRY(hit.resolve());
            if(kind == DictDeleteKind::Pop)
            {
                CL_TRY(code.emit_ldar(0, probe_result_reg));
                CL_TRY(code.emit_dict_entry_value(0, parameter_register(0)));
                CL_TRY(code.emit_star(0, pop_result_reg));
            }
            CL_TRY(code.emit_dict_delete_entry(0, parameter_register(0),
                                               hash_idx_reg));
            if(kind == DictDeleteKind::Pop)
            {
                CL_TRY(code.emit_ldar(0, pop_result_reg));
            }
            CL_TRY(code.emit_return(0));

            CL_TRY(string_hit.resolve());
            if(kind == DictDeleteKind::Pop)
            {
                CL_TRY(code.emit_ldar(0, pop_result_reg));
                CL_TRY(code.emit_return(0));
            }

            CL_TRY(miss.resolve());
            if(kind == DictDeleteKind::Pop)
            {
                JumpTarget key_error(&code);
                CL_TRY(code.emit_lda_constant(0, pop_missing_idx));
                CL_TRY(code.emit_star(0, pop_missing_reg));
                CL_TRY(code.emit_ldar(0, parameter_register(2)));
                CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs,
                                              pop_missing_reg));
                CL_TRY(code.emit_jump_if_true(0, key_error));
                CL_TRY(code.emit_ldar(0, parameter_register(2)));
                CL_TRY(code.emit_return(0));
                CL_TRY(key_error.resolve());
            }
            CL_TRY(emit_missing_key_error(code, key_error_target_idx));
        }

        TValue<CodeObject> code_object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        code_object.extract()->trusted_handler_resolver =
            trusted_handler_resolver;
        Optional<TValue<Tuple>> defaults = Optional<TValue<Tuple>>::none();
        if(kind == DictDeleteKind::Pop)
        {
            defaults = Optional<TValue<Tuple>>::some(
                make_single_default(vm, pop_missing_sentinel));
        }
        return Expected<TValue<Function>>::ok(
            make_generated_dict_method(vm, code_object, defaults));
    }

    static Value normalize_call_keyword_key(ThreadState *thread, Value,
                                            Value key)
    {
        if(auto *text = try_native_cast<String>(key))
        {
            return exact_string_from_contents(thread,
                                              TValue<String>::from_oop(text))
                .raw_value();
        }
        return key;
    }

    static Value normalized_call_keyword_hash(ThreadState *thread, Value,
                                              Value key)
    {
        assert(is_exact_string(thread, key));
        (void)thread;
        return string_hash_normalized(TValue<String>::from_value_unchecked(key))
            .raw_value();
    }

    Expected<TValue<Function>>
    make_dict_insert_if_absent_known_hash_function(VirtualMachine *vm)
    {
        Scope *scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(), scope,
                               vm->get_or_create_interned_string_value(
                                   L"<dict.insert_if_absent_known_hash>"));
        // destination, call keyword key, value, stored hash
        code.configure_positional_function(4);
        NativeFunctionTarget normalize_target;
        normalize_target.fixed2 = normalize_call_keyword_key;
        uint32_t normalize_idx =
            CL_TRY(code.add_native_function_target(normalize_target));
        NativeFunctionTarget hash_target;
        hash_target.fixed2 = normalized_call_keyword_hash;
        uint32_t hash_idx_target =
            CL_TRY(code.add_native_function_target(hash_target));
        {
            CodeObjectBuilder::TemporaryReg scratch(code, 7);
            RegisterIndex hash_idx = scratch[1];
            RegisterIndex first_tombstone = scratch[5];
            RegisterIndex string_result = scratch[6];
            JumpTarget insert(&code), general(&code), missing(&code),
                found(&code);
            CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic2,
                                            normalize_idx));
            CL_TRY(code.emit_star(0, string_result));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs,
                                          parameter_register(1)));
            CL_TRY(code.emit_jump_if_true(0, insert));
            CL_TRY(code.emit_mov(0, parameter_register(1), string_result));
            CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic2,
                                            hash_idx_target));
            CL_TRY(code.emit_star(0, parameter_register(3)));
            CL_TRY(insert.resolve());
            CL_TRY(code.emit_dict_try_string_keyed_insert_if_absent(
                0, parameter_register(0), parameter_register(1),
                parameter_register(2), string_result));
            CL_TRY(code.emit_jump_if_false(0, general));
            CL_TRY(code.emit_ldar(0, string_result));
            CL_TRY(code.emit_return(0));
            CL_TRY(general.resolve());
            CL_TRY(emit_dict_insert_probe(
                code, parameter_register(0), parameter_register(1),
                parameter_register(3), scratch[0], missing, found));
            CL_TRY(missing.resolve());
            CL_TRY(code.emit_dict_insert_new(
                0, parameter_register(0), hash_idx, first_tombstone,
                parameter_register(3), parameter_register(1),
                parameter_register(2)));
            CL_TRY(code.emit_lda_true(0));
            CL_TRY(code.emit_return(0));
            CL_TRY(found.resolve());
            CL_TRY(code.emit_lda_false(0));
            CL_TRY(code.emit_return(0));
        }
        TValue<CodeObject> object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(
            vm->make_immortal_object_value<Function>(
                object, Optional<TValue<String>>::none(),
                Optional<TValue<Tuple>>::none()));
    }

    static std::wstring call_keyword_callable_name(ThreadState *thread,
                                                   Value callable)
    {
        TValue<String> name = thread->class_of_value(callable)->get_name();
        if(has_native_layout<Function>(callable))
        {
            name = callable.get_ptr<Function>()
                       ->code_object.extract()
                       ->name.value();
        }
        else if(has_native_layout<ClassObject>(callable))
        {
            name = callable.get_ptr<ClassObject>()->get_name();
        }
        return std::wstring(name.extract()->data,
                            name.extract()->count.extract());
    }

    Value raise_call_keyword_mapping_error(ThreadState *thread, Value callable,
                                           Value source)
    {
        std::wstring message = call_keyword_callable_name(thread, callable);
        message += L"() argument after ** must be a mapping, not ";
        TValue<String> source_type = thread->class_of_value(source)->get_name();
        message.append(source_type.extract()->data,
                       source_type.extract()->count.extract());
        return thread->set_pending_builtin_exception_string(
            L"TypeError", thread->make_object_value<String>(message));
    }

    Value raise_duplicate_call_keyword(ThreadState *thread, Value callable,
                                       TValue<String> key)
    {
        std::wstring message = call_keyword_callable_name(thread, callable);
        message += L"() got multiple values for keyword argument '";
        message.append(key.extract()->data, key.extract()->count.extract());
        message += L"'";
        return thread->set_pending_builtin_exception_string(
            L"TypeError", thread->make_object_value<String>(message));
    }

    static Value call_keyword_duplicate_error(ThreadState *thread,
                                              Value callable, Value key_text)
    {
        if(!has_native_layout<String>(key_text))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"__str__ returned non-string");
        }
        return raise_duplicate_call_keyword(
            thread, callable, TValue<String>::from_value_unchecked(key_text));
    }

    static Value call_keyword_source_size(ThreadState *, Value, Value,
                                          Value source)
    {
        assert(has_native_layout<Dict>(source));
        return Value::from_smi(
            static_cast<int64_t>(source.get_ptr<Dict>()->size()));
    }

    static Value call_keyword_source_mutated(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"RuntimeError", L"dict mutated during update");
    }

    static Value call_keyword_add_hash(ThreadState *thread, Value, Value,
                                       Value key, Value)
    {
        return normalized_call_keyword_hash(thread, Value::None(), key);
    }

    Expected<TValue<Function>>
    make_call_keyword_error_function(VirtualMachine *vm)
    {
        Scope *scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(), scope,
                               vm->get_or_create_interned_string_value(
                                   L"<duplicate call keyword>"));
        code.configure_positional_function(2);
        uint32_t str_class =
            CL_TRY(code.allocate_constant(Value::from_oop(vm->str_class())));
        NativeFunctionTarget target;
        target.fixed2 = call_keyword_duplicate_error;
        uint32_t error_target = CL_TRY(code.add_native_function_target(target));
        uint32_t str_name = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"__str__")));
        uint32_t type_error = CL_TRY(
            code.allocate_constant(Value::from_oop(vm->builtin_class_by_name(
                vm->get_or_create_interned_string_value(L"TypeError")))));
        uint32_t missing_str = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"object has no __str__")));
        JumpTarget format(&code);
        CL_TRY(code.emit_ldar(0, parameter_register(1)));
        CL_TRY(code.emit_is_instance_of_known_class(0, str_class));
        CL_TRY(code.emit_jump_if_true(0, format));
        {
            CodeObjectBuilder::TemporaryReg args(code);
            CL_TRY(code.emit_mov(0, args[0], parameter_register(1)));
            CL_TRY(code.emit_call_special_method(0, args[0], str_name, 0,
                                                 type_error, missing_str));
            CL_TRY(code.emit_star(0, parameter_register(1)));
        }
        CL_TRY(format.resolve());
        CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic2,
                                        error_target));
        CL_TRY(code.emit_return_or_raise_exception(0));
        TValue<CodeObject> object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(
            vm->make_immortal_object_value<Function>(
                object, Optional<TValue<String>>::none(),
                Optional<TValue<Tuple>>::none()));
    }

    Expected<TValue<Function>>
    make_call_keyword_merge_function(VirtualMachine *vm)
    {
        Scope *scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(), scope,
                               vm->get_or_create_interned_string_value(
                                   L"<merge exact call keywords>"));
        code.configure_positional_function(3);  // callable, destination, source
        uint32_t insert = CL_TRY(code.allocate_constant(
            vm->dict_insert_if_absent_known_hash_function().raw_value()));
        uint32_t error = CL_TRY(code.allocate_constant(
            vm->call_keyword_error_function().raw_value()));
        NativeFunctionTarget size_target;
        size_target.fixed3 = call_keyword_source_size;
        uint32_t size_idx =
            CL_TRY(code.add_native_function_target(size_target));
        NativeFunctionTarget mutated_target;
        mutated_target.fixed0 = call_keyword_source_mutated;
        uint32_t mutated_idx =
            CL_TRY(code.add_native_function_target(mutated_target));
        {
            CodeObjectBuilder::TemporaryReg temps(code, 7);
            RegisterIndex initial_size = temps[0];
            RegisterIndex index = temps[1];
            RegisterIndex entry = temps[2];
            RegisterIndex value = temps[3];
            RegisterIndex hash = temps[4];
            RegisterIndex insert_function = temps[5];
            RegisterIndex error_function = temps[6];
            CL_TRY(code.emit_lda_constant(0, insert));
            CL_TRY(code.emit_star(0, insert_function));
            CL_TRY(code.emit_lda_constant(0, error));
            CL_TRY(code.emit_star(0, error_function));
            CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic3,
                                            size_idx));
            CL_TRY(code.emit_star(0, initial_size));
            CL_TRY(code.emit_lda_smi(0, 0));
            CL_TRY(code.emit_star(0, index));
            JumpTarget loop(&code), done(&code), duplicate(&code),
                mutated(&code);
            CL_TRY(loop.resolve());
            CL_TRY(code.emit_dict_next_entry(0, parameter_register(2), index,
                                             entry));
            CL_TRY(code.emit_jump_if_false(0, done));
            {
                CodeObjectBuilder::TemporaryReg args(code, 4);
                CL_TRY(code.emit_mov(0, args[0], parameter_register(1)));
                CL_TRY(code.emit_mov(0, args[1], entry));
                CL_TRY(code.emit_mov(0, args[2], value));
                CL_TRY(code.emit_mov(0, args[3], hash));
                CL_TRY(
                    code.emit_call_positional(0, insert_function, args[0], 4));
            }
            CL_TRY(code.emit_jump_if_false(0, duplicate));
            CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic3,
                                            size_idx));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs, initial_size));
            CL_TRY(code.emit_jump_if_false(0, mutated));
            CL_TRY(code.emit_loop_jump(0, loop));
            CL_TRY(duplicate.resolve());
            {
                CodeObjectBuilder::TemporaryReg args(code, 2);
                CL_TRY(code.emit_mov(0, args[0], parameter_register(0)));
                CL_TRY(code.emit_mov(0, args[1], entry));
                CL_TRY(
                    code.emit_call_positional(0, error_function, args[0], 2));
            }
            CL_TRY(code.emit_return(0));
            CL_TRY(mutated.resolve());
            CL_TRY(emit_native_error(code, mutated_idx));
            CL_TRY(done.resolve());
            CL_TRY(code.emit_lda_none(0));
            CL_TRY(code.emit_return(0));
        }
        TValue<CodeObject> object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(
            vm->make_immortal_object_value<Function>(
                object, Optional<TValue<String>>::none(),
                Optional<TValue<Tuple>>::none()));
    }

    Expected<TValue<Function>>
    make_call_keyword_add_function(VirtualMachine *vm)
    {
        Scope *scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(
            vm, nullptr, vm->global_builtins_module(), scope,
            vm->get_or_create_interned_string_value(L"<add call keyword>"));
        code.configure_positional_function(
            4);  // callable, destination, key, value
        uint32_t insert = CL_TRY(code.allocate_constant(
            vm->dict_insert_if_absent_known_hash_function().raw_value()));
        uint32_t error = CL_TRY(code.allocate_constant(
            vm->call_keyword_error_function().raw_value()));
        NativeFunctionTarget hash_target;
        hash_target.fixed4 = call_keyword_add_hash;
        uint32_t hash_idx =
            CL_TRY(code.add_native_function_target(hash_target));
        {
            CodeObjectBuilder::TemporaryReg temps(code, 3);
            RegisterIndex hash = temps[0];
            RegisterIndex insert_function = temps[1];
            RegisterIndex error_function = temps[2];
            CL_TRY(code.emit_lda_constant(0, insert));
            CL_TRY(code.emit_star(0, insert_function));
            CL_TRY(code.emit_lda_constant(0, error));
            CL_TRY(code.emit_star(0, error_function));
            CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic4,
                                            hash_idx));
            CL_TRY(code.emit_star(0, hash));
            {
                CodeObjectBuilder::TemporaryReg args(code, 4);
                CL_TRY(code.emit_mov(0, args[0], parameter_register(1)));
                CL_TRY(code.emit_mov(0, args[1], parameter_register(2)));
                CL_TRY(code.emit_mov(0, args[2], parameter_register(3)));
                CL_TRY(code.emit_mov(0, args[3], hash));
                CL_TRY(
                    code.emit_call_positional(0, insert_function, args[0], 4));
            }
            JumpTarget duplicate(&code);
            CL_TRY(code.emit_jump_if_false(0, duplicate));
            CL_TRY(code.emit_lda_none(0));
            CL_TRY(code.emit_return(0));
            CL_TRY(duplicate.resolve());
            {
                CodeObjectBuilder::TemporaryReg args(code, 2);
                CL_TRY(code.emit_mov(0, args[0], parameter_register(0)));
                CL_TRY(code.emit_mov(0, args[1], parameter_register(2)));
                CL_TRY(
                    code.emit_call_positional(0, error_function, args[0], 2));
            }
            CL_TRY(code.emit_return(0));
        }
        TValue<CodeObject> object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(
            vm->make_immortal_object_value<Function>(
                object, Optional<TValue<String>>::none(),
                Optional<TValue<Tuple>>::none()));
    }

    void install_dict_class_methods(VirtualMachine *vm,
                                    ClassObject *type_error_class)
    {
        ThreadState *thread = vm->get_default_thread();
        StackRoot<TValue<Tuple>> update_defaults(
            thread, make_single_default(vm, Value::None()));
        StackRoot<TValue<Tuple>> fromkeys_defaults(
            thread, make_single_default(vm, Value::None()));
        BuiltinIntrinsicMethod methods[] = {
            builtin_intrinsic_method(L"__new__", native_dict_new,
                                     L"Create a dict object."),
            builtin_intrinsic_method(L"__str__", native_dict_repr,
                                     L"Return str(self)."),
            builtin_intrinsic_method(L"__repr__", native_dict_repr,
                                     L"Return repr(self)."),
            builtin_intrinsic_method(L"__len__", native_dict_len,
                                     L"Return len(self)."),
            builtin_intrinsic_method(L"__iter__", native_dict_iter,
                                     L"Return an iterator over the keys."),
            builtin_intrinsic_method(L"clear", native_dict_clear),
            builtin_intrinsic_method(L"copy", native_dict_copy),
            builtin_intrinsic_method(L"keys", native_dict_keys),
            builtin_intrinsic_method(L"values", native_dict_values),
            builtin_intrinsic_method(L"items", native_dict_items),
            builtin_intrinsic_method(L"popitem", native_dict_popitem),
            with_defaults(
                builtin_intrinsic_method(L"update", native_dict_update),
                update_defaults.value()),
            with_defaults(
                builtin_intrinsic_method(L"fromkeys", native_dict_fromkeys),
                fromkeys_defaults.value()),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->dict_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");

        ClassObject *cls = vm->dict_class();
        DescriptorFlags method_flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        auto install_generated =
            [&](const wchar_t *name_text, DictReadKind kind,
                TrustedHandlerResolver resolver = nullptr) {
                TValue<String> name =
                    vm->get_or_create_interned_string_value(name_text);
                bool stored = cls->define_own_property(
                    vm->get_default_thread(), name,
                    unwrap_bootstrap_expected(
                        vm,
                        make_dict_read_function(vm, name, kind,
                                                type_error_class, resolver),
                        "creating generated dict read function")
                        .raw_value(),
                    method_flags);
                assert(stored);
                (void)stored;
            };
        auto install_generated_insert =
            [&](const wchar_t *name_text, DictInsertKind kind,
                TrustedHandlerResolver resolver = nullptr) {
                TValue<String> name =
                    vm->get_or_create_interned_string_value(name_text);
                bool stored = cls->define_own_property(
                    vm->get_default_thread(), name,
                    unwrap_bootstrap_expected(
                        vm,
                        make_dict_insert_function(vm, name, kind,
                                                  type_error_class, resolver),
                        "creating generated dict insertion function")
                        .raw_value(),
                    method_flags);
                assert(stored);
                (void)stored;
            };
        TValue<String> equal_name =
            vm->get_or_create_interned_string_value(L"__eq__");
        TValue<Function> equal = unwrap_bootstrap_expected(
            vm, make_dict_equal_function(vm, equal_name),
            "creating dict equality");
        TValue<String> not_equal_name =
            vm->get_or_create_interned_string_value(L"__ne__");
        TValue<Function> not_equal = unwrap_bootstrap_expected(
            vm, make_dict_not_equal_function(vm, not_equal_name, equal),
            "creating dict inequality");
        bool equal_stored =
            cls->define_own_property(vm->get_default_thread(), equal_name,
                                     equal.raw_value(), method_flags);
        bool not_equal_stored =
            cls->define_own_property(vm->get_default_thread(), not_equal_name,
                                     not_equal.raw_value(), method_flags);
        assert(equal_stored && not_equal_stored);
        (void)equal_stored;
        (void)not_equal_stored;
        install_generated(L"__getitem__", DictReadKind::GetItem,
                          resolve_trusted_dict_getitem_handler);
        install_generated_insert(L"__setitem__", DictInsertKind::SetItem,
                                 resolve_trusted_dict_setitem_handler);
        {
            TValue<String> name =
                vm->get_or_create_interned_string_value(L"__delitem__");
            bool stored = cls->define_own_property(
                vm->get_default_thread(), name,
                unwrap_bootstrap_expected(
                    vm,
                    make_dict_delete_function(
                        vm, name, DictDeleteKind::DelItem, type_error_class,
                        Value::None(), resolve_trusted_dict_delitem_handler),
                    "creating generated dict delitem function")
                    .raw_value(),
                method_flags);
            assert(stored);
            (void)stored;
        }

        install_generated(L"__contains__", DictReadKind::Contains,
                          resolve_trusted_dict_contains_handler);
        install_generated(L"get", DictReadKind::Get);
        TValue<Tuple> pop_missing_sentinel =
            vm->make_immortal_object_value<Tuple>(0);
        {
            TValue<String> name =
                vm->get_or_create_interned_string_value(L"pop");
            bool stored = cls->define_own_property(
                vm->get_default_thread(), name,
                unwrap_bootstrap_expected(
                    vm,
                    make_dict_delete_function(vm, name, DictDeleteKind::Pop,
                                              type_error_class,
                                              pop_missing_sentinel.raw_value()),
                    "creating generated dict pop function")
                    .raw_value(),
                method_flags);
            assert(stored);
            (void)stored;
        }
        install_generated_insert(L"setdefault", DictInsertKind::SetDefault);
    }

    void install_dict_python_methods(VirtualMachine *vm,
                                     ModuleObject *implementation_module)
    {
        ClassObject *dict_class = vm->dict_class();
        assert(dict_class->current_mro_shape_and_contents_validity_cell() ==
               nullptr);
        assert(
            dict_class
                ->current_mro_and_metaclass_mro_shape_and_contents_validity_cell() ==
            nullptr);
        assert(
            dict_class->attached_mro_shape_and_contents_validity_cell_count() ==
            0);
        assert(dict_class->current_constructor_thunk() == nullptr);
        const wchar_t *method_names[] = {L"update", L"__new__"};
        const wchar_t *helper_names[] = {L"_clover_dict_update",
                                         L"_clover_dict_new"};

        for(size_t idx = 0; idx < std::size(method_names); ++idx)
        {
            TValue<String> helper_name =
                vm->get_or_create_interned_string_value(helper_names[idx]);
            Value function =
                implementation_module->get_own_property(helper_name);
            if(!has_native_layout<Function>(function))
            {
                fatal("trusted builtin_implementations.py did not define dict "
                      "method");
            }

            TValue<String> method_name =
                vm->get_or_create_interned_string_value(method_names[idx]);
            StorageLocation location =
                dict_class->get_shape()->resolve_present_property(method_name);
            assert(location.is_found());
            dict_class->write_storage_location(vm->get_default_thread(),
                                               location, function);
        }
    }

    TValue<Dict> Dict::copy(ThreadState *thread) const
    {
        return thread->make_object_value<Dict>(thread, *this);
    }

    Value Dict::keys()
    {
        return make_object_value<DictKeysView>(TValue<Dict>::from_oop(this))
            .raw_value();
    }

    Value Dict::values()
    {
        return make_object_value<DictValuesView>(TValue<Dict>::from_oop(this))
            .raw_value();
    }

    Value Dict::items()
    {
        return make_object_value<DictItemsView>(TValue<Dict>::from_oop(this))
            .raw_value();
    }

    Value Dict::popitem(ThreadState *thread)
    {
        if(empty())
        {
            return thread->set_pending_builtin_exception_none(L"KeyError");
        }

        const Entry *items = entries();
        const int32_t *indices = buckets();
        int32_t last_entry_idx = -1;
        for(size_t entry_idx = 0; entry_idx < backing->size(); ++entry_idx)
        {
            if(items[entry_idx].valid())
            {
                last_entry_idx = static_cast<int32_t>(entry_idx);
            }
        }
        assert(last_entry_idx >= 0);
        Entry last = items[last_entry_idx];
        int64_t last_hash_idx = -1;
        for(size_t hash_idx = 0; hash_idx < backing->bucket_count; ++hash_idx)
        {
            if(indices[hash_idx] == last_entry_idx)
            {
                last_hash_idx = static_cast<int64_t>(hash_idx);
                break;
            }
        }
        assert(last_hash_idx >= 0);
        StackRoot<Value> last_key(thread, last.key);
        StackRoot<Value> last_value(thread, last.value);
        delete_entry_at_slot(thread, static_cast<size_t>(last_hash_idx));
        StackRoot<TValue<Tuple>> result(thread,
                                        thread->make_object_value<Tuple>(2));
        result.extract()->initialize_item_unchecked(thread, 0,
                                                    last_key.value());
        result.extract()->initialize_item_unchecked(thread, 1,
                                                    last_value.value());
        return result.raw_value();
    }

    static bool can_use_string_keyed_dict(ThreadState *thread, const Dict *dict,
                                          Value key)
    {
        return is_exact_dict_string_key_shape(thread, dict) &&
               is_exact_string(thread, key);
    }

    Expected<void> Dict::update_from_dict(ThreadState *thread, Dict *other)
    {
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<TValue<Dict>> source(thread, TValue<Dict>::from_oop(other));
        return update_from_dict(thread, self.borrow(), source.borrow());
    }

    Expected<void> Dict::update_from_dict(ThreadState *thread,
                                          Borrowed<TValue<Dict>> self,
                                          Borrowed<TValue<Dict>> source)
    {
        Dict *dst = self.extract();
        const Dict *src = source.extract();
        for(size_t idx = 0; idx < src->backing->size(); ++idx)
        {
            Entry entry = src->entries()[idx];
            if(!entry.valid())
                continue;
            entry.key.assert_not_vm_sentinel();
            entry.value.assert_not_vm_sentinel();
            if(can_use_string_keyed_dict(thread, dst, entry.key))
            {
                dst->string_keyed_insert(
                    thread, TValue<String>::from_value_unchecked(entry.key),
                    entry.value);
                continue;
            }
            dst->maybe_promote_to_general_shape(thread);
            // Equality can remove this pair from the source.
            StackRoot<> key(thread, entry.key);
            StackRoot<> value(thread, entry.value);
            CL_TRY(insert_with_known_hash(thread, self, key.borrow(),
                                          value.borrow(), entry.hash));
            src = source.extract();
            dst = self.extract();
        }
        return Expected<void>::ok();
    }

    template <typename Sequence>
    static Value from_sequence_keys(ThreadState *thread,
                                    Borrowed<TValue<Sequence>> keys,
                                    Borrowed<> value)
    {
        StackRoot<TValue<Dict>> result(thread,
                                       thread->make_object_value<Dict>(thread));
        const Sequence *src = keys.extract();
        Dict *dst = result.extract();
        Value fill = value.value();
        for(size_t idx = 0; idx < src->size(); ++idx)
        {
            Value key = src->item_unchecked(idx);
            if(can_use_string_keyed_dict(thread, dst, key))
            {
                dst->string_keyed_insert(
                    thread, TValue<String>::from_value_unchecked(key), fill);
                continue;
            }
            StackRoot<> live_key(thread, key);
            CL_TRY(Dict::set_item(thread, result.borrow(), live_key.borrow(),
                                  value));
            src = keys.extract();
            dst = result.extract();
            fill = value.value();
        }
        return result.raw_value();
    }

    Value Dict::from_tuple_keys(ThreadState *thread, Tuple *keys, Value value)
    {
        StackRoot<TValue<Tuple>> source(thread, TValue<Tuple>::from_oop(keys));
        StackRoot<> fill(thread, value);
        return from_tuple_keys(thread, source.borrow(), fill.borrow());
    }

    Value Dict::from_tuple_keys(ThreadState *thread,
                                Borrowed<TValue<Tuple>> keys, Borrowed<> value)
    {
        return from_sequence_keys(thread, keys, value);
    }

    Value Dict::from_list_keys(ThreadState *thread, List *keys, Value value)
    {
        StackRoot<TValue<List>> source(thread, TValue<List>::from_oop(keys));
        StackRoot<> fill(thread, value);
        return from_list_keys(thread, source.borrow(), fill.borrow());
    }

    Value Dict::from_list_keys(ThreadState *thread, Borrowed<TValue<List>> keys,
                               Borrowed<> value)
    {
        return from_sequence_keys(thread, keys, value);
    }

    Dict::Iterator::Iterator(const Dict *dict, size_t idx)
        : dict(dict), idx(idx)
    {
        skip_dead_entries();
    }

    Dict::EntryView Dict::Iterator::operator*() const
    {
        assert(idx < dict->backing->size());
        const Entry &entry = dict->entries()[idx];
        assert(entry.valid());
        return EntryView{entry.key, entry.value};
    }

    Dict::Iterator &Dict::Iterator::operator++()
    {
        assert(idx <= dict->backing->size());
        if(idx < dict->backing->size())
        {
            ++idx;
            skip_dead_entries();
        }
        return *this;
    }

    bool Dict::Iterator::operator==(const Iterator &other) const
    {
        return dict == other.dict && idx == other.idx;
    }

    bool Dict::Iterator::operator!=(const Iterator &other) const
    {
        return !(*this == other);
    }

    void Dict::Iterator::skip_dead_entries()
    {
        const Entry *items = dict->entries();
        while(idx < dict->backing->size() && !items[idx].valid())
        {
            ++idx;
        }
    }

    Dict::Iterator Dict::begin() const { return Iterator(this, 0); }

    Dict::Iterator Dict::end() const { return Iterator(this, backing->size()); }

    bool Dict::entry_at(size_t idx, EntryView &out) const
    {
        if(idx >= backing->size())
        {
            return false;
        }
        const Entry &entry = entries()[idx];
        if(!entry.valid())
        {
            return false;
        }
        out = EntryView{entry.key, entry.value};
        return true;
    }

    Expected<Value> Dict::get_item(ThreadState *thread, Value key)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            ItemResult result = string_keyed_get_if_present(thread, str);
            if(result.found)
                return Expected<Value>::ok(result.value);
            return Expected<Value>::from_value_unchecked(
                dict_missing_key_error(thread, key));
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        return get_item(thread, self.borrow(), live_key.borrow());
    }

    Expected<Dict::ItemResult> Dict::get_item_if_present(ThreadState *thread,
                                                         Value key)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            return Expected<ItemResult>::ok(
                string_keyed_get_if_present(thread, str));
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        return get_item_if_present(thread, self.borrow(), live_key.borrow());
    }

    Expected<Value> Dict::get_item_or_default(ThreadState *thread, Value key,
                                              Value default_value)
    {
        default_value.assert_not_vm_sentinel();
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            ItemResult result = string_keyed_get_if_present(thread, str);
            return Expected<Value>::ok(result.found ? result.value
                                                    : default_value);
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        StackRoot<> live_default(thread, default_value);
        return get_item_or_default(thread, self.borrow(), live_key.borrow(),
                                   live_default.borrow());
    }

    Expected<void> Dict::set_item(ThreadState *thread, Value key, Value value)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            string_keyed_insert(thread, str, value);
            return Expected<void>::ok();
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        StackRoot<> live_value(thread, value);
        return set_item(thread, self.borrow(), live_key.borrow(),
                        live_value.borrow());
    }

    Expected<void> Dict::del_item(ThreadState *thread, Value key)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            if(string_keyed_delete(thread, str).is_exception_marker())
                return Expected<void>::propagate_exception(thread);
            return Expected<void>::ok();
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        return del_item(thread, self.borrow(), live_key.borrow());
    }

    Expected<bool> Dict::contains(ThreadState *thread, Value key)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            return Expected<bool>::ok(string_keyed_contains(thread, str));
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        return contains(thread, self.borrow(), live_key.borrow());
    }

    Expected<Value> Dict::pop(ThreadState *thread, Value key)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            ItemResult result = string_keyed_pop_if_present(thread, str);
            if(result.found)
                return Expected<Value>::ok(result.value);
            return Expected<Value>::from_value_unchecked(
                dict_missing_key_error(thread, key));
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        return pop(thread, self.borrow(), live_key.borrow());
    }

    Expected<Dict::ItemResult> Dict::pop_item_if_present(ThreadState *thread,
                                                         Value key)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            return Expected<ItemResult>::ok(
                string_keyed_pop_if_present(thread, str));
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        return pop_item_if_present(thread, self.borrow(), live_key.borrow());
    }

    Expected<Value> Dict::setdefault(ThreadState *thread, Value key,
                                     Value default_value)
    {
        SetDefaultResult result =
            CL_TRY(setdefault_with_presence(thread, key, default_value));
        return Expected<Value>::ok(result.value);
    }

    Expected<Dict::SetDefaultResult>
    Dict::setdefault_with_presence(ThreadState *thread, Value key,
                                   Value default_value)
    {
        if(can_use_string_keyed_dict(thread, this, key))
        {
            auto str = TValue<String>::from_value_unchecked(key);
            return Expected<SetDefaultResult>::ok(
                string_keyed_setdefault(thread, str, default_value));
        }
        StackRoot<TValue<Dict>> self(thread, TValue<Dict>::from_oop(this));
        StackRoot<> live_key(thread, key);
        StackRoot<> live_default(thread, default_value);
        return setdefault_with_presence(
            thread, self.borrow(), live_key.borrow(), live_default.borrow());
    }

    Expected<Value> Dict::get_item_for_str(ThreadState *thread,
                                           TValue<String> key)
    {
        return get_item(thread, key.raw_value());
    }

    Expected<void> Dict::set_item_for_str(ThreadState *thread,
                                          TValue<String> key, Value value)
    {
        return set_item(thread, key.raw_value(), value);
    }

    Expected<void> Dict::del_item_for_str(ThreadState *thread,
                                          TValue<String> key)
    {
        return del_item(thread, key.raw_value());
    }

    Expected<bool> Dict::contains_for_str(ThreadState *thread,
                                          TValue<String> key)
    {
        return contains(thread, key.raw_value());
    }

    Expected<Value> Dict::pop_for_str(ThreadState *thread, TValue<String> key)
    {
        return pop(thread, key.raw_value());
    }

    Expected<Value> Dict::setdefault_for_str(ThreadState *thread,
                                             TValue<String> key,
                                             Value default_value)
    {
        return setdefault(thread, key.raw_value(), default_value);
    }

    Dict::ItemResult Dict::string_keyed_get_if_present(ThreadState *thread,
                                                       TValue<String> key) const
    {
        int32_t idx = *find_entry(thread, key);
        if(idx < 0)
            return {Value::None(), false};
        return {entries()[idx].value, true};
    }

    Dict::ItemResult Dict::string_keyed_pop_if_present(ThreadState *thread,
                                                       TValue<String> key)
    {
        int32_t *entry = find_entry(thread, key);
        int32_t idx = *entry;
        if(idx < 0)
            return {Value::None(), false};
        Entry &stored = entries()[idx];
        StackRoot<> result(thread, stored.value);
        stored.invalidate();
        *entry = tombstone;
        --n_valid_entries;
        return {result.value(), true};
    }

    Dict::SetDefaultResult Dict::string_keyed_setdefault(ThreadState *thread,
                                                         TValue<String> key,
                                                         Value default_value)
    {
        TValue<SMI> hash = string_keyed_hash(thread, key);
        auto *entry = find_entry_with_provided_hash(thread, key, hash);
        if(*entry >= 0)
            return {entries()[*entry].value, true};
        insert_absent(thread, key, default_value, hash, entry);
        return {default_value, false};
    }

    void Dict::promote_to_general_shape(ThreadState *thread)
    {
        assert(is_exact_dict_string_key_shape(thread, this));
        set_shape(thread, thread->get_exact_dict_general_shape());
        increment_table_generation();
    }

    void Dict::maybe_promote_to_general_shape(ThreadState *thread)
    {
        if(is_exact_dict_string_key_shape(thread, this))
        {
            promote_to_general_shape(thread);
        }
    }

    Expected<size_t> Dict::find_entry_slot_for_general_insert(
        ThreadState *thread, Borrowed<TValue<Dict>> self,
        Borrowed<> borrowed_key, TValue<SMI> hash_smi)
    {
        Dict *dict = self.extract();
        Value key = borrowed_key.value();
        while(true)
        {
            Probe probe = dict->probe_start(hash_smi);
            const int32_t *indices = dict->buckets();
            const Entry *items = dict->entries();

            while(true)
            {
                int32_t entry_status = indices[probe.hash_idx];
                if(entry_status == not_present)
                {
                    if(dict->needs_resize_for_insert())
                    {
                        // Absence is proved. Rehash without repeating equality
                        // callbacks, which may themselves mutate the
                        // dictionary.
                        dict->grow(thread);
                        indices = dict->buckets();
                        probe = dict->probe_start(hash_smi);
                        while(indices[probe.hash_idx] != not_present)
                        {
                            dict->probe_advance(probe);
                        }
                    }
                    return Expected<size_t>::ok(dict->probe_write_slot(probe));
                }
                if(entry_status == tombstone)
                {
                    dict->probe_record_tombstone(probe, entry_status);
                    dict->probe_advance(probe);
                    continue;
                }

                Entry entry = items[entry_status];
                if(entry.hash == hash_smi)
                {
                    if(entry.key == key)
                    {
                        return Expected<size_t>::ok(probe.hash_idx);
                    }

                    StackRoot<Value> candidate_key(thread, entry.key);
                    bool equal = CL_TRY(thread->test_equal(entry.key, key));
                    dict = self.extract();
                    indices = dict->buckets();
                    items = dict->entries();
                    key = borrowed_key.value();
                    if(!dict->entry_still_matches(probe.table_generation,
                                                  probe.hash_idx, entry_status,
                                                  candidate_key.value()))
                    {
                        break;
                    }
                    if(!dict->probe_recorded_tombstone_still_available(probe))
                    {
                        dict->probe_clear_recorded_tombstone(probe);
                    }
                    if(equal)
                    {
                        return Expected<size_t>::ok(probe.hash_idx);
                    }
                }

                dict->probe_advance(probe);
            }
        }
    }

    Expected<int32_t> Dict::find_entry_index_for_general_lookup(
        ThreadState *thread, Borrowed<TValue<Dict>> self,
        Borrowed<> borrowed_key, TValue<SMI> hash_smi)
    {
        Dict *dict = self.extract();
        Value key = borrowed_key.value();
        while(true)
        {
            Probe probe = dict->probe_start(hash_smi);
            const int32_t *indices = dict->buckets();
            const Entry *items = dict->entries();

            while(true)
            {
                int32_t entry_status = indices[probe.hash_idx];
                if(entry_status == not_present)
                {
                    return Expected<int32_t>::ok(not_present);
                }
                if(entry_status == tombstone)
                {
                    dict->probe_advance(probe);
                    continue;
                }

                Entry entry = items[entry_status];
                if(entry.hash == hash_smi)
                {
                    if(entry.key == key)
                    {
                        return Expected<int32_t>::ok(entry_status);
                    }

                    StackRoot<Value> candidate_key(thread, entry.key);
                    bool equal = CL_TRY(thread->test_equal(entry.key, key));
                    dict = self.extract();
                    indices = dict->buckets();
                    items = dict->entries();
                    key = borrowed_key.value();
                    if(!dict->entry_still_matches(probe.table_generation,
                                                  probe.hash_idx, entry_status,
                                                  candidate_key.value()))
                    {
                        break;
                    }
                    if(equal)
                    {
                        return Expected<int32_t>::ok(entry_status);
                    }
                }

                dict->probe_advance(probe);
            }
        }
    }

    Expected<int64_t> Dict::find_entry_slot_for_general_lookup(
        ThreadState *thread, Borrowed<TValue<Dict>> self,
        Borrowed<> borrowed_key, TValue<SMI> hash_smi)
    {
        Dict *dict = self.extract();
        Value key = borrowed_key.value();
        while(true)
        {
            Probe probe = dict->probe_start(hash_smi);
            const int32_t *indices = dict->buckets();
            const Entry *items = dict->entries();

            while(true)
            {
                int32_t entry_status = indices[probe.hash_idx];
                if(entry_status == not_present)
                {
                    return Expected<int64_t>::ok(-1);
                }
                if(entry_status == tombstone)
                {
                    dict->probe_advance(probe);
                    continue;
                }

                Entry entry = items[entry_status];
                if(entry.hash == hash_smi)
                {
                    if(entry.key == key)
                    {
                        return Expected<int64_t>::ok(
                            static_cast<int64_t>(probe.hash_idx));
                    }

                    StackRoot<Value> candidate_key(thread, entry.key);
                    bool equal = CL_TRY(thread->test_equal(entry.key, key));
                    dict = self.extract();
                    indices = dict->buckets();
                    items = dict->entries();
                    key = borrowed_key.value();
                    if(!dict->entry_still_matches(probe.table_generation,
                                                  probe.hash_idx, entry_status,
                                                  candidate_key.value()))
                    {
                        break;
                    }
                    if(equal)
                    {
                        return Expected<int64_t>::ok(
                            static_cast<int64_t>(probe.hash_idx));
                    }
                }

                dict->probe_advance(probe);
            }
        }
    }

    Expected<Value> Dict::get_item(ThreadState *thread,
                                   Borrowed<TValue<Dict>> self, Borrowed<> key)
    {
        ItemResult result = CL_TRY(get_item_if_present(thread, self, key));
        if(!result.found)
        {
            return Expected<Value>::from_value_unchecked(
                dict_missing_key_error(thread, key.value()));
        }
        return Expected<Value>::ok(result.value);
    }

    Expected<Dict::ItemResult>
    Dict::get_item_if_present(ThreadState *thread, Borrowed<TValue<Dict>> self,
                              Borrowed<> key)
    {
        Dict *dict = self.extract();
        Value key_value = key.value();
        if(can_use_string_keyed_dict(thread, dict, key_value))
        {
            auto str = TValue<String>::from_value_unchecked(key_value);
            return Expected<ItemResult>::ok(
                dict->string_keyed_get_if_present(thread, str));
        }
        dict->maybe_promote_to_general_shape(thread);
        key_value.assert_not_vm_sentinel();

        TValue<SMI> hash = CL_TRY(thread->hash_value(key_value));
        int32_t idx = CL_TRY(
            find_entry_index_for_general_lookup(thread, self, key, hash));
        if(idx < 0)
        {
            return Expected<ItemResult>::ok(ItemResult{Value::None(), false});
        }
        return Expected<ItemResult>::ok(
            ItemResult{self.extract()->entries()[idx].value, true});
    }

    Expected<Value> Dict::get_item_or_default(ThreadState *thread,
                                              Borrowed<TValue<Dict>> self,
                                              Borrowed<> key,
                                              Borrowed<> default_value)
    {
        default_value.value().assert_not_vm_sentinel();
        ItemResult result = CL_TRY(get_item_if_present(thread, self, key));
        return Expected<Value>::ok(result.found ? result.value
                                                : default_value.value());
    }

    Expected<void> Dict::set_item(ThreadState *thread,
                                  Borrowed<TValue<Dict>> self, Borrowed<> key,
                                  Borrowed<> value)
    {
        Dict *dict = self.extract();
        Value key_value = key.value();
        if(can_use_string_keyed_dict(thread, dict, key_value))
        {
            auto str = TValue<String>::from_value_unchecked(key_value);
            dict->string_keyed_insert(thread, str, value.value());
            return Expected<void>::ok();
        }
        dict->maybe_promote_to_general_shape(thread);
        key_value.assert_not_vm_sentinel();
        value.value().assert_not_vm_sentinel();

        TValue<SMI> hash = CL_TRY(thread->hash_value(key_value));

        return insert_with_known_hash(thread, self, key, value, hash);
    }

    Expected<void> Dict::del_item(ThreadState *thread,
                                  Borrowed<TValue<Dict>> self, Borrowed<> key)
    {
        Dict *dict = self.extract();
        Value key_value = key.value();
        if(can_use_string_keyed_dict(thread, dict, key_value))
        {
            auto str = TValue<String>::from_value_unchecked(key_value);
            if(dict->string_keyed_delete(thread, str).is_exception_marker())
                return Expected<void>::propagate_exception(thread);
            return Expected<void>::ok();
        }
        dict->maybe_promote_to_general_shape(thread);
        key_value.assert_not_vm_sentinel();

        TValue<SMI> hash = CL_TRY(thread->hash_value(key_value));
        int64_t entry_slot =
            CL_TRY(find_entry_slot_for_general_lookup(thread, self, key, hash));
        if(entry_slot < 0)
        {
            (void)dict_missing_key_error(thread, key.value());
            return Expected<void>::propagate_exception(thread);
        }

        dict = self.extract();
        int32_t idx = dict->buckets()[static_cast<size_t>(entry_slot)];
        assert(idx >= 0);
        (void)idx;
        dict->delete_entry_at_slot(thread, static_cast<size_t>(entry_slot));
        return Expected<void>::ok();
    }

    Expected<bool> Dict::contains(ThreadState *thread,
                                  Borrowed<TValue<Dict>> self, Borrowed<> key)
    {
        Dict *dict = self.extract();
        Value key_value = key.value();
        if(can_use_string_keyed_dict(thread, dict, key_value))
        {
            auto str = TValue<String>::from_value_unchecked(key_value);
            return Expected<bool>::ok(dict->string_keyed_contains(thread, str));
        }
        dict->maybe_promote_to_general_shape(thread);
        key_value.assert_not_vm_sentinel();

        TValue<SMI> hash = CL_TRY(thread->hash_value(key_value));
        int32_t idx = CL_TRY(
            find_entry_index_for_general_lookup(thread, self, key, hash));
        return Expected<bool>::ok(idx >= 0);
    }

    Expected<Value> Dict::pop(ThreadState *thread, Borrowed<TValue<Dict>> self,
                              Borrowed<> key)
    {
        ItemResult result = CL_TRY(pop_item_if_present(thread, self, key));
        if(!result.found)
        {
            return Expected<Value>::from_value_unchecked(
                dict_missing_key_error(thread, key.value()));
        }
        return Expected<Value>::ok(result.value);
    }

    Expected<Dict::ItemResult>
    Dict::pop_item_if_present(ThreadState *thread, Borrowed<TValue<Dict>> self,
                              Borrowed<> key)
    {
        Dict *dict = self.extract();
        Value key_value = key.value();
        if(can_use_string_keyed_dict(thread, dict, key_value))
        {
            auto str = TValue<String>::from_value_unchecked(key_value);
            return Expected<ItemResult>::ok(
                dict->string_keyed_pop_if_present(thread, str));
        }
        dict->maybe_promote_to_general_shape(thread);
        key_value.assert_not_vm_sentinel();

        TValue<SMI> hash = CL_TRY(thread->hash_value(key_value));
        int64_t entry_slot =
            CL_TRY(find_entry_slot_for_general_lookup(thread, self, key, hash));
        if(entry_slot < 0)
        {
            return Expected<ItemResult>::ok(ItemResult{Value::None(), false});
        }

        dict = self.extract();
        int32_t idx = dict->buckets()[static_cast<size_t>(entry_slot)];
        assert(idx >= 0);
        StackRoot<Value> result(thread, dict->entries()[idx].value);
        dict->delete_entry_at_slot(thread, static_cast<size_t>(entry_slot));
        return Expected<ItemResult>::ok(ItemResult{result.value(), true});
    }

    Expected<Value> Dict::setdefault(ThreadState *thread,
                                     Borrowed<TValue<Dict>> self,
                                     Borrowed<> key, Borrowed<> default_value)
    {
        SetDefaultResult result =
            CL_TRY(setdefault_with_presence(thread, self, key, default_value));
        return Expected<Value>::ok(result.value);
    }

    Expected<Dict::SetDefaultResult>
    Dict::setdefault_with_presence(ThreadState *thread,
                                   Borrowed<TValue<Dict>> self, Borrowed<> key,
                                   Borrowed<> default_value)
    {
        Dict *dict = self.extract();
        Value key_value = key.value();
        if(can_use_string_keyed_dict(thread, dict, key_value))
        {
            auto str = TValue<String>::from_value_unchecked(key_value);
            return Expected<SetDefaultResult>::ok(dict->string_keyed_setdefault(
                thread, str, default_value.value()));
        }
        dict->maybe_promote_to_general_shape(thread);
        key_value.assert_not_vm_sentinel();
        default_value.value().assert_not_vm_sentinel();

        TValue<SMI> hash = CL_TRY(thread->hash_value(key_value));

        size_t entry_slot =
            CL_TRY(find_entry_slot_for_general_insert(thread, self, key, hash));
        dict = self.extract();
        int32_t &bucket = dict->buckets()[entry_slot];
        if(bucket >= 0)
        {
            return Expected<SetDefaultResult>::ok(
                SetDefaultResult{dict->entries()[bucket].value, true});
        }

        Value fallback = default_value.value();
        dict->write_new_at_slot(thread, bucket, hash, key.value(), fallback);
        return Expected<SetDefaultResult>::ok(
            SetDefaultResult{fallback, false});
    }

    Expected<void> Dict::insert_with_known_hash(ThreadState *thread,
                                                Borrowed<TValue<Dict>> self,
                                                Borrowed<> key,
                                                Borrowed<> value,
                                                TValue<SMI> hash)
    {
        size_t entry_slot =
            CL_TRY(find_entry_slot_for_general_insert(thread, self, key, hash));
        Dict *dict = self.extract();
        int32_t &bucket = dict->buckets()[entry_slot];
        if(bucket < 0)
        {
            dict->write_new_at_slot(thread, bucket, hash, key.value(),
                                    value.value());
        }
        else
        {
            dict->write_existing(thread, bucket, value.value());
        }

        return Expected<void>::ok();
    }

    const int32_t *Dict::find_entry(ThreadState *thread,
                                    TValue<String> key) const
    {
        return find_entry_with_provided_hash(thread, key,
                                             string_keyed_hash(thread, key));
    }

    int32_t *Dict::find_entry(ThreadState *thread, TValue<String> key)
    {
        return find_entry_with_provided_hash(thread, key,
                                             string_keyed_hash(thread, key));
    }

    int32_t *Dict::find_entry_with_provided_hash(ThreadState *thread,
                                                 TValue<String> key,
                                                 TValue<SMI> hash_smi)
    {
        const Dict *self = this;
        return const_cast<int32_t *>(
            self->find_entry_with_provided_hash(thread, key, hash_smi));
    }

    const int32_t *
    Dict::find_entry_with_provided_hash(ThreadState *thread, TValue<String> key,
                                        TValue<SMI> hash_smi) const
    {
        uint64_t hash = hash_smi.extract();
        const int32_t *indices = buckets();
        const Entry *items = entries();
        const uint32_t mask = hash_mask;

        uint32_t hash_idx = hash & mask;
        int32_t tombstone_hash_idx = -1;
        while(true)
        {
            int32_t entry_idx = indices[hash_idx];
            if(entry_idx == not_present)
            {
                if(tombstone_hash_idx == -1)
                    tombstone_hash_idx = hash_idx;
                return &indices[tombstone_hash_idx];
            }
            if(entry_idx == tombstone)
            {
                if(tombstone_hash_idx == -1)
                {
                    tombstone_hash_idx = hash_idx;
                }
                hash_idx = (hash_idx + 1) & mask;
                continue;
            }
            if(string_keyed_equal(
                   thread, key,
                   TValue<String>::from_value_unchecked(items[entry_idx].key)))
            {
                return &indices[hash_idx];
            }

            hash_idx = (hash_idx + 1) & mask;
        }
    }

    Value Dict::string_keyed_lookup(ThreadState *thread,
                                    TValue<String> key) const
    {
        const int32_t *iidx = find_entry(thread, key);
        int32_t idx = *iidx;
        if(idx >= 0)
        {
            const Entry &e = entries()[idx];
            if(e.valid())
            {
                return e.value;
            }
        }
        return dict_missing_key_error(thread, key.raw_value());
    }

    Value Dict::string_keyed_delete(ThreadState *thread, TValue<String> key)
    {
        int32_t *iidx = find_entry(thread, key);
        int32_t idx = *iidx;
        if(idx >= 0)
        {
            entries()[idx].invalidate();
            *iidx = tombstone;
            --n_valid_entries;
            return Value::None();
        }
        return dict_missing_key_error(thread, key.raw_value());
    }

    void Dict::string_keyed_insert(ThreadState *thread, TValue<String> key,
                                   Value value)
    {
        value.assert_not_vm_sentinel();

        // Separating the probe lets cache hits tail-call it without the
        // stack frame needed to compute a missing hash.
        return insert_hashed(thread, key, value,
                             string_keyed_hash(thread, key));
    }

    void Dict::insert_hashed(ThreadState *thread, TValue<String> key,
                             Value value, TValue<SMI> hash)
    {
        int32_t *bucket = &buckets()[hash.extract() & hash_mask];
        int32_t idx = *bucket;
        if(idx >= 0 && entries()[idx].key == key.raw_value())
            return write_existing(thread, idx, value);

        // A tombstone cannot establish absence.
        if(idx != not_present)
            return insert_colliding(thread, key, value, hash);

        if(needs_resize_for_insert() ||
           is_unremembered_old(backing->normal_generation_state()))
            return insert_absent(thread, key, value, hash, bucket);

        write_new_at_slot(thread, *bucket, hash, key.raw_value(), value);
    }

    void Dict::insert_absent(ThreadState *thread, TValue<String> key,
                             Value value, TValue<SMI> hash, int32_t *bucket)
    {
        // Growth changes the mask and compacts tombstones. The key is still
        // absent, so only a vacant bucket needs to be found.
        if(needs_resize_for_insert())
            return copy_stored_entry(thread, key.raw_value(), value, hash);
        write_new_at_slot(thread, *bucket, hash, key.raw_value(), value);
    }

    void Dict::insert_colliding(ThreadState *thread, TValue<String> key,
                                Value value, TValue<SMI> hash)
    {
        auto *entry = find_entry_with_provided_hash(thread, key, hash);
        if(*entry >= 0)
            return write_existing(thread, *entry, value);
        insert_absent(thread, key, value, hash, entry);
    }

    bool Dict::string_keyed_insert_if_absent(ThreadState *thread,
                                             TValue<String> key, Value value)
    {
        assert(is_exact_dict_string_key_shape(thread, this));
        value.assert_not_vm_sentinel();

        TValue<SMI> hash = string_keyed_hash(thread, key);
        int32_t *entry = find_entry_with_provided_hash(thread, key, hash);
        if(*entry >= 0)
        {
            return false;
        }
        insert_absent(thread, key, value, hash, entry);
        return true;
    }

    Optional<TValue<String>>
    Dict::merge_string_keyed_unique(ThreadState *thread, const Dict *source)
    {
        assert(is_exact_dict_string_key_shape(thread, this));
        assert(is_exact_dict_string_key_shape(thread, source));
        for(EntryView entry: *source)
        {
            TValue<String> key =
                TValue<String>::from_value_unchecked(entry.key);
            if(!string_keyed_insert_if_absent(thread, key, entry.value))
            {
                return Optional<TValue<String>>::some(key);
            }
        }
        return Optional<TValue<String>>::none();
    }

    bool Dict::string_keyed_contains(ThreadState *thread,
                                     TValue<String> key) const
    {
        return *find_entry(thread, key) >= 0;
    }

    void Dict::clear()
    {
        backing->entry_count = TValue<SMI>::from_smi(0);
        n_valid_entries = 0;
        increment_table_generation();
        std::fill_n(buckets(), backing->bucket_count, not_present);
    }

    void Dict::grow(ThreadState *thread)
    {
        if(unlikely(backing->bucket_count > UINT32_MAX / 2))
            fatal("Dictionary bucket count exceeds supported range");
        auto *next =
            thread->make_internal_raw<DictBacking>(backing->bucket_count * 2);
        size_t offset = next->buckets_offset();
        int32_t *indices = next->buckets(offset);
        uint32_t mask = next->bucket_count - 1;
        // The new backing is young and unpublished. Compact in insertion order
        // without running equality or hash callbacks.
        for(const Entry &entry: std::span(entries(), entry_storage_size()))
        {
            if(!entry.valid())
                continue;
            uint32_t slot = entry.hash.extract() & mask;
            while(indices[slot] != not_present)
                slot = (slot + 1) & mask;
            indices[slot] = static_cast<int32_t>(next->size());
            next->append(entry.key, entry.value, entry.hash);
        }
        assert(next->size() == n_valid_entries);
        barrier_store<BarrierStrategy::OwnerFirst>(thread, this, &Dict::backing,
                                                   next);
        buckets_offset = offset;
        hash_mask = mask;
        increment_table_generation();
    }

}  // namespace cl
