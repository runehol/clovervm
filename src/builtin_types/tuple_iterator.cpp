#include "builtin_types/tuple_iterator.h"
#include "object_model/class_object.h"
#include "object_model/native_function.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

namespace cl
{
    static Value native_tuple_iterator_iter(ThreadState *thread, Value self)
    {
        (void)CL_TRY(TValue<TupleIterator>::from_value_or_raise(
            thread, self, L"TypeError",
            L"tuple_iterator.__iter__ expects a tuple_iterator receiver"));
        return self;
    }

    static Value native_tuple_iterator_next(ThreadState *thread, Value self)
    {
        TValue<TupleIterator> iterator_value =
            CL_TRY(TValue<TupleIterator>::from_value_or_raise(
                thread, self, L"TypeError",
                L"tuple_iterator.__next__ expects a tuple_iterator receiver"));
        TupleIterator *iterator = iterator_value.extract();
        int64_t index_smi = iterator->index.extract();
        int64_t length_smi = iterator->length.extract();
        assert(index_smi >= 0);
        assert(length_smi >= 0);
        size_t index = static_cast<size_t>(index_smi);
        if(index >= static_cast<size_t>(length_smi))
        {
            return thread->set_pending_stop_iteration_no_value();
        }

        iterator->index =
            TValue<SMI>::from_smi(static_cast<int64_t>(index + 1));
        Tuple *tuple = iterator->tuple.extract();
        return tuple->item_unchecked(index);
    }

    BuiltinClassDefinition make_tuple_iterator_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::TupleIterator};
        ClassObject *cls = ClassObject::make_builtin_class<TupleIterator>(
            vm, vm->get_or_create_interned_string_value(L"tuple_iterator"), 0,
            nullptr, 0, vm->object_class(), SubclassPolicy::Disallowed);
        const BuiltinIntrinsicMethod methods[] = {
            builtin_intrinsic_method(L"__iter__", native_tuple_iterator_iter),
            builtin_intrinsic_method(L"__next__", native_tuple_iterator_next),
        };
        unwrap_bootstrap_expected(vm,
                                  install_builtin_intrinsic_methods(
                                      vm, cls, methods, std::size(methods)),
                                  "installing intrinsic methods");
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Internal);
    }

}  // namespace cl
