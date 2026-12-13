#ifndef CL_INTERPRETER_H
#define CL_INTERPRETER_H

#include "memory/root.h"
#include "object_model/value.h"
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

    Value run_interpreter(Value *stack_frame, CodeObject *code_object,
                          uint32_t start_pc, ThreadState *thread);
}  // namespace cl

#endif  // CL_INTERPRETER_H
