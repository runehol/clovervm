#ifndef CL_INTERPRETER_H
#define CL_INTERPRETER_H

#include "memory/root.h"
#include "object_model/value.h"
#include "util/compiler.h"
#include <cstdint>

namespace cl
{
    class AttributeReadDescriptor;
    class CodeObject;
    class ThreadState;
    enum class OperatorOperandOrder;

    struct OperatorCallbackFrame
    {
        Value *fp;
        const uint8_t *&pc;
        CodeObject *&code;
        Value &accumulator;
    };

    enum class OperatorCallOutcome
    {
        Returned,
        BindingFailed,
        CallFailed,
    };

    struct OperatorCallResult
    {
        OperatorCallOutcome outcome;
        Value value;
    };

    // The selected entry needs generic invocation. The caller roots
    // operands in original order. On failure the exception remains pending.
    [[nodiscard]] OperatorCallResult invoke_operator_candidate_slow(
        ThreadState &thread, OperatorCallbackFrame frame,
        const AttributeReadDescriptor &selected, const StackRoot<> &operand0,
        const StackRoot<> &operand1, const StackRoot<> &operand2,
        OperatorOperandOrder order, uint32_t n_user_args);

    [[nodiscard]] Value
    search_acquired_iterator_with_reentry(ThreadState &thread,
                                          OperatorCallbackFrame frame,
                                          Value iterator, Value needle);

    // The adapter takes the callable followed by n_args positional values.
    // Its signature supplies the padded size of the entire parameter area.
    extern "C"
    {
        [[nodiscard]] PRESERVE_NONE Value cl_outermost_entry(
            Value callable, const Value *args, uintptr_t n_args, void *dispatch,
            CodeObject *adapter, ThreadState *thread);
        [[nodiscard]] PRESERVE_NONE Value cl_recursive_entry(
            Value callable, const Value *args, uintptr_t n_args, void *dispatch,
            CodeObject *adapter, ThreadState *thread);
        // Enter by tail branch with the raising compiled frame still intact.
        [[nodiscard]] PRESERVE_NONE Value cl_propagate_jit_exception(
            Value, Value *fp, const uint8_t *continuation, void *, CodeObject *,
            ThreadState *thread);
        extern const char cl_native_adapters_begin;
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    [[nodiscard]] PRESERVE_NONE Value cl_interpreter_to_intrinsic##n(          \
        Value callable, Value *arguments, const uint8_t *pc, void *dispatch,   \
        CodeObject *code, ThreadState *thread);                                \
    extern const char cl_resume_interpreter_from_intrinsic##n;
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    [[nodiscard]] PRESERVE_NONE Value cl_interpreter_to_extension##n(          \
        Value callable, Value *arguments, const uint8_t *pc, void *dispatch,   \
        CodeObject *code, ThreadState *thread);                                \
    extern const char cl_resume_interpreter_from_extension##n;
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
#if defined(__aarch64__)
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    extern const char cl_resume_jit_from_extension##n;
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
#endif
        extern const char cl_native_adapters_end;
        extern const char cl_outermost_return;
        extern const char cl_recursive_return;
    }

    Value run_interpreter(Value callable, const Value *args, uint32_t n_args,
                          CodeObject *adapter, ThreadState *thread);
}  // namespace cl

#endif  // CL_INTERPRETER_H
