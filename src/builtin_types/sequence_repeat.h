#ifndef CL_SEQUENCE_REPEAT_H
#define CL_SEQUENCE_REPEAT_H

#include "builtin_types/int.h"
#include "bytecode/code_object.h"
#include "object_model/class_object.h"
#include "object_model/shape.h"
#include "runtime/exception_propagation.h"
#include "runtime/virtual_machine.h"
#include "util/fixed_wide_string.h"
#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl
{
    [[nodiscard]] inline Expected<int64_t>
    sequence_repeat_count(ThreadState *thread, Value count)
    {
        if(count.is_smi())
            return Expected<int64_t>::ok(count.get_smi());
        SmiViewStorage storage;
        return bigint_to_int64(thread,
                               intlike_value_bigint_view(count, &storage));
    }

    [[nodiscard]] inline Expected<size_t>
    sequence_repeat_size(ThreadState *thread, size_t length, int64_t count)
    {
        if(count <= 0 || length == 0)
            return Expected<size_t>::ok(0);
        // Both the list backing and the inline tuple store SMI lengths.
        if(static_cast<uint64_t>(count) >
           static_cast<size_t>(value_smi_max) / length)
            return Expected<size_t>::raise_exception(
                thread, L"MemoryError", L"repeated sequence is too large");
        return Expected<size_t>::ok(length * static_cast<size_t>(count));
    }

    template <class Sequence, FixedWideString ReceiverError>
    static Value native_sequence_repeat(ThreadState *thread, Value self,
                                        Value count)
    {
        if(!has_native_layout<Sequence>(self))
            return thread->set_pending_builtin_exception_string(
                L"TypeError", ReceiverError.c_str());
        if(!is_intlike_value(count))
            return Value::NotImplemented();
        int64_t n = CL_TRY(sequence_repeat_count(thread, count));
        return Sequence::repeat(thread,
                                TValue<Sequence>::from_value_assumed(self), n);
    }

    template <class Sequence, TrustedHandlerOperandOrder Order>
    static Value trusted_sequence_repeat(ThreadState *thread, Value left,
                                         Value right)
    {
        if constexpr(Order == TrustedHandlerOperandOrder::Reflected)
            std::swap(left, right);
        int64_t n = CL_TRY(sequence_repeat_count(thread, right));
        return Sequence::repeat(thread,
                                TValue<Sequence>::from_value_assumed(left), n);
    }

    template <class Sequence, TrustedHandlerOperandOrder Order>
    using RepeatHandler =
        TrustedHandlerDefinition<trusted_sequence_repeat<Sequence, Order>,
                                 TrustedHandlerEffects::Allocate |
                                     TrustedHandlerEffects::MayEnterSafepoint |
                                     TrustedHandlerEffects::MayRaise>;

    template <class Sequence>
    class RepeatResolver final
        : public TrustedHandlerResolverBase<
              RepeatHandler<Sequence, TrustedHandlerOperandOrder::Normal>,
              RepeatHandler<Sequence, TrustedHandlerOperandOrder::Reflected>>
    {
    public:
        static TrustedResolution resolve(VirtualMachine *vm, ShapeKey left,
                                         ShapeKey right,
                                         TrustedHandlerOperandOrder order,
                                         TrustedHandlerArity arity)
        {
            if(order == TrustedHandlerOperandOrder::Reflected)
                std::swap(left, right);
            if(arity != TrustedHandlerArity::Binary ||
               vm->shape_for_key(left)->get_class() !=
                   vm->class_for_native_layout(Sequence::native_layout) ||
               (right != ShapeKey::from_value(Value::from_smi(0)) &&
                right != ShapeKey::from_value(Value::False()) &&
                right != ShapeKey::from_shape(
                             vm->int_class()->get_instance_root_shape())))
                return TrustedResolution::no_trusted_handler_call_untrusted();
            if(order == TrustedHandlerOperandOrder::Reflected)
                return RepeatHandler<
                    Sequence,
                    TrustedHandlerOperandOrder::Reflected>::resolution();
            return RepeatHandler<
                Sequence, TrustedHandlerOperandOrder::Normal>::resolution();
        }
    };
}  // namespace cl
#endif
