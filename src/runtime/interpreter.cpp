#include "runtime/interpreter.h"
#include "runtime/expanded_call.h"

#include "api/extension_handle.h"
#include "builtin_types/dict.h"
#include "builtin_types/float.h"
#include "builtin_types/hash.h"
#include "builtin_types/int.h"
#include "builtin_types/list.h"
#include "builtin_types/property.h"
#include "builtin_types/range_iterator.h"
#include "builtin_types/slice.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "bytecode/bytecode_operands.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_print.h"
#include "gc/write_barrier.h"
#include "import_system/import_system.h"
#include "import_system/module_global.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/jit_code_object.h"
#include "jit/jit_compiler.h"
#include "jit/jit_config.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/cell.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/instance.h"
#include "object_model/property_storage.h"
#include "object_model/slot_dict.h"
#include "object_model/static_method.h"
#include "object_model/validity_cell.h"
#include "object_model/value.h"
#include "runtime/call_target.h"
#include "runtime/exception_handling.h"
#include "runtime/exception_object.h"
#include "runtime/method_call.h"
#include "runtime/operator_frame.h"
#include "runtime/operator_walk.h"
#include "runtime/os_error.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <absl/container/inlined_vector.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fmt/core.h>
#include <fmt/format.h>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cl
{
    static constexpr int32_t KeywordDestKwargsDict = 0;

    static int64_t count_redundant_sign_bits(int64_t value)
    {
        uint64_t magnitude_bits = value < 0 ? ~static_cast<uint64_t>(value)
                                            : static_cast<uint64_t>(value);
        return static_cast<int64_t>(std::countl_zero(magnitude_bits) - 1);
    }

#define PARAMS                                                                 \
    Value accumulator, Value *fp, const uint8_t *pc, void *dispatch,           \
        CodeObject *code_object, ThreadState *thread
#define ARGS accumulator, fp, pc, dispatch, code_object, thread
#define INTERP_CC PRESERVE_NONE

    using DispatchTableEntry = Value(INTERP_CC *)(PARAMS);

    static ALWAYSINLINE DispatchTableEntry
    dispatch_binary_operator_from_continuation(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        const uint8_t *continuation_pc, const uint8_t *next_pc);

    [[maybe_unused]] static ALWAYSINLINE bool is_stack_frame_aligned(Value *fp)
    {
        return (reinterpret_cast<uintptr_t>(fp) % FrameAlignmentBytes) == 0;
    }

    struct DispatchTable
    {
        DispatchTableEntry table[BytecodeTableSize];
    };

#define START(len)                                                             \
    static constexpr uint32_t instr_len = len;                                 \
    auto *dispatch_fun =                                                       \
        reinterpret_cast<DispatchTable *>(dispatch)->table[pc[instr_len]]
#define COMPLETE()                                                             \
    pc += instr_len;                                                           \
    MUSTTAIL return dispatch_fun(ARGS)

#define START_BINARY_ACC_SMI()                                                 \
    START(2);                                                                  \
    Value a = accumulator;                                                     \
    Value b = Value::from_smi(int8_t(pc[1]))

#define START_UNARY_ACC()                                                      \
    START(1);                                                                  \
    Value a = accumulator

#define A_NOT_SMI() ((a.as.integer & value_not_smi_mask) != 0)
#define A_OR_B_NOT_SMI()                                                       \
    (((a.as.integer | b.as.integer) & value_not_smi_mask) != 0)

    [[maybe_unused]] static NOINLINE ExceptionalTarget
    resolve_exceptional_frame_exit(ThreadState *thread, Value *fp,
                                   const uint8_t *pc, CodeObject *code_object);

    static std::wstring format_name_error_message(TValue<String> name)
    {
        String *str = name.extract();
        size_t n_chars = size_t(str->count.extract());
        std::wstring result = L"name '";
        result.append(str->data, n_chars);
        result += L"' is not defined";
        return result;
    }

    NOINLINE INTERP_CC Value raise_unknown_opcode_exception(PARAMS)
    {
        (void)thread->set_pending_builtin_exception_string(L"SystemError",
                                                           L"Unknown opcode");
        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    static NOINLINE ExceptionalTarget
    set_builtin_exception_and_resolve_frame_exit(ThreadState *thread, Value *fp,
                                                 const uint8_t *pc,
                                                 CodeObject *code_object,
                                                 const wchar_t *type_name,
                                                 const wchar_t *message)
    {
        (void)thread->set_pending_builtin_exception_string(type_name, message);
        return resolve_exceptional_frame_exit(thread, fp, pc, code_object);
    }

    static NOINLINE ExceptionalTarget set_name_error_and_resolve_frame_exit(
        ThreadState *thread, Value *fp, const uint8_t *pc,
        CodeObject *code_object, TValue<String> name)
    {
        std::wstring message = format_name_error_message(name);
        (void)thread->set_pending_builtin_exception_string(L"NameError",
                                                           message.c_str());
        return resolve_exceptional_frame_exit(thread, fp, pc, code_object);
    }

    NOINLINE INTERP_CC Value raise_value_error_negative_shift_count(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"ValueError",
            L"negative shift count");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value raise_overflow_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"OverflowError", L"integer overflow");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value zero_division_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"ZeroDivisionError",
            L"division by zero");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value unsupported_shift_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"unsupported operand type(s) for shift");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value invalid_range_iteration_state_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"SystemError",
            L"invalid range iteration state");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value active_exception_required_system_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"SystemError",
            L"active exception required");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value exception_handler_type_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"catching classes that do not inherit from BaseException is not "
            L"implemented yet");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value
    exception_marker_without_pending_exception_system_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"SystemError",
            L"exception marker without pending exception");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value
    exception_marker_native_return_without_pending_exception_system_error(
        PARAMS)
    {
        (void)thread->set_pending_builtin_exception_string(
            L"SystemError",
            L"exception marker native return without pending exception");
        thread->restore_native_caller(fp);
        return Value::exception_marker();
    }

    static RegisterIndex local_slot_for_error(const CodeObject *code_object,
                                              const uint8_t *pc)
    {
        BytecodeHeader header = read_bytecode_header(pc);
        int32_t offset = int32_t(read_operand(pc, header.layout().operand(0)));
        return code_object->register_for_frame_offset(offset);
    }

    NOINLINE INTERP_CC Value unbound_local_error(PARAMS)
    {
        RegisterIndex slot_idx = local_slot_for_error(code_object, pc);
        assert(uint32_t(slot_idx) < code_object->local_scope.extract()->size());
        {
            TValue<String> name =
                code_object->local_scope.extract()->get_name_by_slot_index(
                    slot_idx);
            std::wstring message = L"cannot access local variable '";
            message.append(name.extract()->data,
                           size_t(name.extract()->count.extract()));
            message += L"' where it is not associated with a value";
            ExceptionalTarget target =
                set_builtin_exception_and_resolve_frame_exit(
                    thread, fp, pc, code_object, L"UnboundLocalError",
                    message.c_str());
            fp = target.fp;
            code_object = target.code_object;
            pc = target.interpreted_pc;
        }
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value empty_cell_error(PARAMS)
    {
        RegisterIndex slot_idx = local_slot_for_error(code_object, pc);
        RegisterIndex first_local =
            int32_t(code_object->get_padded_n_parameters()) + FrameHeaderSize;
        if(slot_idx < first_local ||
           uint32_t(slot_idx - first_local) >= code_object->n_freevars)
        {
            MUSTTAIL return unbound_local_error(ARGS);
        }
        {
            TValue<String> name =
                code_object->get_local_scope_ptr()->get_name_by_slot_index(
                    slot_idx);
            std::wstring message = L"cannot access free variable '";
            message.append(name.extract()->data,
                           size_t(name.extract()->count.extract()));
            message +=
                L"' where it is not associated with a value in enclosing scope";
            ExceptionalTarget target =
                set_builtin_exception_and_resolve_frame_exit(
                    thread, fp, pc, code_object, L"NameError", message.c_str());
            fp = target.fp;
            code_object = target.code_object;
            pc = target.interpreted_pc;
        }
        START(0);
        COMPLETE();
    }

    template <const BytecodeFormatInfo &Layout>
    NOINLINE INTERP_CC Value module_global_name_error(PARAMS)
    {
        uint32_t name_idx = read_operand<Layout, 0>(pc);
        TValue<String> name = TValue<String>::from_value_assumed(
            code_object->constant_table[name_idx].value());
        ExceptionalTarget target = set_name_error_and_resolve_frame_exit(
            thread, fp, pc, code_object, name);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value module_global_assignment_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"NameError", L"cannot assign global");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value attribute_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"AttributeError", L"");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value attribute_assignment_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"AttributeError",
            L"cannot assign attribute");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value propagate_pending_exception(PARAMS)
    {
        assert(thread->has_pending_exception());
        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

// Unwrap an Expected-like result inside an opcode handler. Unlike CL_TRY, this
// dispatches through the interpreter exception table instead of returning the
// exception marker directly.
#define INTERP_TRY(expr)                                                       \
    ({                                                                         \
        auto cl_opcode_try_result = (expr);                                    \
        if(unlikely(!cl_opcode_try_result))                                    \
        {                                                                      \
            MUSTTAIL return propagate_pending_exception(ARGS);                 \
        }                                                                      \
        cl_opcode_try_result.value();                                          \
    })

    [[nodiscard]] static Expected<void>
    assign_dispatch_entry(Expected<DispatchTableEntry> result,
                          DispatchTableEntry &entry)
    {
        entry = CL_TRY(std::move(result));
        return Expected<void>::ok();
    }

    [[nodiscard]] static Expected<void>
    lookup_guarded_call_target(ThreadState *thread, Value callable,
                               std::optional<CallTargetDescriptor> &out)
    {
        out = CL_TRY(resolve_call_target(thread, callable));
        return Expected<void>::ok();
    }

    NOINLINE INTERP_CC Value wrong_arity_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"wrong number of arguments");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value keyword_call_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"invalid keyword argument");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    static constexpr size_t kObjectCacheLineBytes = 128;
    static constexpr size_t kObjectCacheLineStartOffset = 16;
    static constexpr uint32_t kMaxFactoryInlineSlotCount =
        (kObjectCacheLineBytes - kObjectCacheLineStartOffset -
         sizeof(Instance)) /
        sizeof(Value);
    static constexpr uint32_t kDefaultFactoryInlineSlotCount =
        kMaxFactoryInlineSlotCount - 1;
    static_assert(sizeof(Instance) +
                      sizeof(Value) * kDefaultFactoryInlineSlotCount <=
                  kObjectCacheLineBytes - kObjectCacheLineStartOffset);

    static ALWAYSINLINE void
    initialize_frame_header(Value *new_fp, Value *previous_fp,
                            CodeObject *return_code_object,
                            const uint8_t *return_pc)
    {
        // These are frame payload cells, not Python values. Keep real heap
        // objects as tagged Values, and store raw VM pointers as integer bits.
        new_fp[FrameHeaderPreviousFpOffset] =
            encode_frame_payload_ptr(previous_fp);
        new_fp[FrameHeaderCompiledReturnPcOffset] = Value::not_present();
        new_fp[FrameHeaderReturnCodeObjectOffset] =
            Value::from_oop(return_code_object);
        new_fp[FrameHeaderReturnPcOffset] = encode_frame_payload_ptr(return_pc);
    }

    static ALWAYSINLINE void restore_frame_header(Value *&fp,
                                                  const uint8_t *&pc,
                                                  CodeObject *&code_object)
    {
        pc = decode_frame_payload_ptr<const uint8_t *>(
            fp[FrameHeaderReturnPcOffset]);
        code_object =
            fp[FrameHeaderReturnCodeObjectOffset].get_ptr<CodeObject>();
        fp = decode_frame_payload_ptr<Value *>(fp[FrameHeaderPreviousFpOffset]);
    }

    static ALWAYSINLINE Value *continuation_slots(Value *fp,
                                                  CodeObject *code_object)
    {
        assert(code_object->has_continuation_slots());
        return code_object->interpreter_frame_low(fp) + 1;
    }

    static ALWAYSINLINE void publish_native_frame(ThreadState *thread,
                                                  Value *fp,
                                                  CodeObject *code_object)
    {
        thread->publish_native_frame(fp, Value::from_oop(code_object));
    }

    template <typename Invoke>
    static OperatorCallResult
    bind_and_call_special_method(ThreadState &thread, Value receiver,
                                 const AttributeReadDescriptor &selected,
                                 Invoke &&invoke)
    {
        Value hook = execute_attribute_read(thread, receiver, selected);
        if(hook.is_exception_marker())
        {
            return {OperatorCallOutcome::BindingFailed, hook};
        }
        assert(!hook.is_not_present());
        StackRoot<> hook_root(&thread, hook);
        Value result = invoke(hook_root.value());
        return {result.is_exception_marker() ? OperatorCallOutcome::CallFailed
                                             : OperatorCallOutcome::Returned,
                result};
    }

    template <typename Callback>
    static auto
    with_interpreter_reentry(ThreadState *thread, Value *fp, const uint8_t *&pc,
                             CodeObject *&code_object, Value &accumulator,
                             Callback &&callback)
    {
        const uint32_t offset = code_object->offset_for_interpreted_pc(pc);
        StackHeapRoot<CodeObject> code_root(thread, code_object);
        StackRoot<> accumulator_root(thread, accumulator);
        // Outgoing call operands still occupy ordinary caller slots here.
        // The native adapter starts below that live frame extent and restores
        // this frontier on both normal and exceptional return.
        publish_native_frame(thread, fp, code_object);
        auto result = callback();
        code_object = code_root.get();
        accumulator = accumulator_root.value();
        pc = code_root->interpreted_pc_for_offset(offset);
        return result;
    }

    NOINLINE OperatorCallResult invoke_operator_candidate_slow(
        ThreadState &thread, OperatorCallbackFrame frame,
        const AttributeReadDescriptor &selected, const StackRoot<> &operand0,
        const StackRoot<> &operand1, const StackRoot<> &operand2,
        OperatorOperandOrder order, uint32_t n_user_args)
    {
        assert(selected.is_found());
        assert(selected.plan.kind !=
               AttributeReadPlanKind::BindFunctionReceiver);
        assert(n_user_args <= 2);
        assert(order == OperatorOperandOrder::Normal || n_user_args != 0);

        const bool reflected = order == OperatorOperandOrder::Reflected;
        const auto &receiver = reflected ? operand1 : operand0;
        const auto &argument = reflected ? operand0 : operand1;
        return with_interpreter_reentry(
            &thread, frame.fp, frame.pc, frame.code, frame.accumulator, [&] {
                return bind_and_call_special_method(
                    thread, receiver.value(), selected, [&](Value hook) {
                        return thread.call_value_positional(hook, n_user_args,
                                                            argument.value(),
                                                            operand2.value());
                    });
            });
    }

    NOINLINE Value search_acquired_iterator_with_reentry(
        ThreadState &thread, OperatorCallbackFrame frame, Value iterator,
        Value needle)
    {
        StackRoot<> iterator_root(&thread, iterator);
        StackRoot<> needle_root(&thread, needle);
        return with_interpreter_reentry(
            &thread, frame.fp, frame.pc, frame.code, frame.accumulator, [&] {
                return thread.call_clovervm_function(
                    thread.get_machine()
                        ->membership_acquired_iterator_function(),
                    iterator_root.value(), needle_root.value());
            });
    }

    [[nodiscard]] NOINLINE static Expected<ResolvedCallTarget>
    resolve_call_with_reentry(ThreadState *thread, Value *fp,
                              const uint8_t *&pc, CodeObject *&code_object,
                              Value &accumulator, Value callable)
    {
        return with_interpreter_reentry(
            thread, fp, pc, code_object, accumulator,
            [&] { return resolve_call_slow(*thread, callable); });
    }

    static Value service_committed_safepoint(ThreadState *thread, Value *fp,
                                             const uint8_t *pc,
                                             CodeObject *code_object,
                                             Value accumulator)
    {
        thread->publish_safepoint(PublishedFrameState::interpreter(
            fp, pc, *code_object, accumulator));
        return thread->handle_safepoint(accumulator, fp, pc, code_object);
    }

    NOINLINE static INTERP_CC Value
    op_committed_safepoint_with_accumulator_slow(PARAMS)
    {
        accumulator = service_committed_safepoint(thread, fp, pc, code_object,
                                                  accumulator);

        START(0);
        COMPLETE();
    }

    [[maybe_unused]] static NOINLINE ExceptionalTarget
    resolve_exceptional_frame_exit(ThreadState *thread, Value *fp,
                                   const uint8_t *pc, CodeObject *code_object)
    {
        assert(thread->has_pending_exception());

        const uint8_t *continuation_pc = pc + 1;
        for(;;)
        {
            // Exception tables cover the bytecode instruction that raised or
            // returned into an exceptional path. The loop carries continuation
            // pcs: the first iteration uses the byte after the raising
            // instruction, and caller-frame iterations use the saved return pc.
            // Subtracting one byte is sufficient because no instruction is
            // smaller than one byte. For multi-byte instructions this may land
            // in the middle of the instruction, but the protected table range
            // covers the whole instruction, so membership is unchanged.
            uint32_t continuation_offset =
                code_object->offset_for_interpreted_pc(continuation_pc);
            assert(continuation_offset > 0);
            const ExceptionTableEntry *entry =
                code_object->find_exception_handler(continuation_offset - 1);
            if(entry != nullptr)
            {
                return {
                    fp, code_object,
                    code_object->interpreted_pc_for_offset(entry->handler_pc),
                    nullptr};
            }

            restore_frame_header(fp, continuation_pc, code_object);
        }
    }

    static Expected<void> reject_set_name_notifications_until_supported(
        ThreadState *thread, Value *fp, CodeObject *body_code)
    {
        TValue<String> set_name_name(thread->dunder_name(DunderName::SetName));

        Scope *local_scope = body_code->get_local_scope_ptr();
        for(uint32_t slot_idx = 0; slot_idx < local_scope->size(); ++slot_idx)
        {
            if(!local_scope->slot_is_named(slot_idx))
            {
                continue;
            }

            Value value = fp[body_code->frame_offset_for_register(slot_idx)];
            if(value.is_not_present())
            {
                continue;
            }

            Value callable;
            Value self;
            if(load_method(thread, value, set_name_name, callable, self))
            {
                return Expected<void>::raise_exception(
                    thread, L"TypeError",
                    L"__set_name__ notifications are not implemented yet");
            }
        }
        return Expected<void>::ok();
    }

    static constexpr RegisterIndex ClassBodyNameParameter = 0;
    static constexpr RegisterIndex ClassBodyBasesParameter = 1;

    static Expected<Value> build_class_from_frame(ThreadState *thread,
                                                  Value *fp,
                                                  CodeObject *body_code)
    {
        TValue<String> class_name = TValue<String>::from_value_assumed(
            fp[body_code->frame_offset_for_register(ClassBodyNameParameter)]);
        TValue<Tuple> bases = TValue<Tuple>::from_value_assumed(
            fp[body_code->frame_offset_for_register(ClassBodyBasesParameter)]);

        StackRoot<TValue<ClassObject>> cls(
            thread, CL_TRY(ClassObject::make(
                        thread, thread->get_machine()->type_class(), class_name,
                        kDefaultFactoryInlineSlotCount, bases)));
        Scope *local_scope = body_code->get_local_scope_ptr();
        for(uint32_t slot_idx = 0; slot_idx < local_scope->size(); ++slot_idx)
        {
            if(!local_scope->slot_is_named(slot_idx))
            {
                continue;
            }

            Value value = fp[body_code->frame_offset_for_register(slot_idx)];
            if(value.is_not_present())
            {
                continue;
            }
            TValue<String> name = local_scope->get_name_by_slot_index(slot_idx);
            if(string_eq(name, thread->dunder_name(DunderName::Class)))
            {
                return Expected<Value>::raise_exception(
                    thread, L"TypeError",
                    L"__class__ shadowing in class bodies is not supported");
            }
            if(!CL_TRY(cls.extract()->set_own_property(thread, name, value)))
            {
                return Expected<Value>::raise_exception(
                    thread, L"TypeError",
                    L"cannot set read-only class attribute");
            }
        }
        CL_TRY(reject_set_name_notifications_until_supported(thread, fp,
                                                             body_code));
        return Expected<Value>::ok(Value::from_oop(cls.extract()));
    }

    NOINLINE INTERP_CC Value not_iterator_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"object is not an iterator");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value range_zero_step_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"ValueError",
            L"range() arg 3 must not be zero");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value init_returned_non_none_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"__init__ should return None, not a value");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value assertion_error(PARAMS)
    {
        (void)thread->set_pending_builtin_exception_none(L"AssertionError");
        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value assertion_error_with_message(PARAMS)
    {
        (void)thread->set_pending_exception_object(
            make_exception_object_with_arg(
                thread,
                TValue<ClassObject>::from_oop(
                    thread->class_for_builtin_name(L"AssertionError")),
                INTERP_TRY(
                    TValue<String>::from_value_checked(thread, accumulator))
                    .raw_value()));
        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE static void materialize_pending_stop_iteration(ThreadState *thread)
    {
        Value value = thread->pending_stop_iteration_value();
        ClassObject *stop_iteration =
            thread->class_for_native_layout(NativeLayoutId::StopIteration);
        TValue<ClassObject> cls = TValue<ClassObject>::from_oop(stop_iteration);
        TValue<StopIterationObject> exception =
            value.is_not_present()
                ? make_stop_iteration_object_no_value(thread, cls)
                : make_stop_iteration_object_with_value(thread, cls, value);
        (void)thread->set_pending_exception_object(
            TValue<Exception>::from_value_assumed(exception.raw_value()));
    }

    static INTERP_CC Value op_lda_active_exception(PARAMS)
    {
        if(!thread->has_pending_exception())
        {
            MUSTTAIL return active_exception_required_system_error(ARGS);
        }
        if(thread->pending_exception_kind() ==
           PendingExceptionKind::StopIteration)
        {
            materialize_pending_stop_iteration(thread);
        }
        else if(thread->pending_exception_kind() !=
                PendingExceptionKind::Object)
        {
            MUSTTAIL return active_exception_required_system_error(ARGS);
        }

        accumulator = thread->pending_exception_object().raw_value();
        START(1);
        COMPLETE();
    }

    static INTERP_CC Value op_active_exception_is_instance(PARAMS)
    {
        if(!thread->has_pending_exception())
        {
            MUSTTAIL return active_exception_required_system_error(ARGS);
        }
        if(!has_native_layout<ClassObject>(accumulator))
        {
            MUSTTAIL return exception_handler_type_error(ARGS);
        }

        ClassObject *handler_class = accumulator.get_ptr<ClassObject>();
        ClassObject *exception_class = nullptr;
        switch(thread->pending_exception_kind())
        {
            case PendingExceptionKind::Object:
                exception_class = thread->pending_exception_object()
                                      .extract()
                                      ->get_shape()
                                      ->get_class();
                break;
            case PendingExceptionKind::StopIteration:
                exception_class = thread->class_for_native_layout(
                    NativeLayoutId::StopIteration);
                break;
            case PendingExceptionKind::None:
                MUSTTAIL return active_exception_required_system_error(ARGS);
        }

        accumulator = exception_class == handler_class ||
                              is_subclass_of(exception_class, handler_class)
                          ? Value::True()
                          : Value::False();
        START(1);
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_drain_active_exception_into(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DrainActiveExceptionInto)
                .format_info(Width);
        if(!thread->has_pending_exception())
        {
            MUSTTAIL return active_exception_required_system_error(ARGS);
        }
        if(thread->pending_exception_kind() ==
           PendingExceptionKind::StopIteration)
        {
            materialize_pending_stop_iteration(thread);
        }
        else if(thread->pending_exception_kind() !=
                PendingExceptionKind::Object)
        {
            MUSTTAIL return active_exception_required_system_error(ARGS);
        }

        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        fp[reg] = thread->pending_exception_object().raw_value();
        thread->clear_pending_exception();
        COMPLETE();
    }

    static INTERP_CC Value op_clear_active_exception(PARAMS)
    {
        thread->clear_pending_exception();
        START(1);
        COMPLETE();
    }

    static INTERP_CC Value op_reraise_active_exception(PARAMS)
    {
        if(!thread->has_pending_exception())
        {
            MUSTTAIL return active_exception_required_system_error(ARGS);
        }

        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE static TValue<Exception>
    make_raise_exception_object(ThreadState *thread, Value raised)
    {
        if(TValueTraits<Exception>::is_instance(raised))
        {
            return TValue<Exception>::from_value_assumed(raised);
        }
        if(has_native_layout<ClassObject>(raised))
        {
            ClassObject *cls = raised.get_ptr<ClassObject>();
            if(!is_subclass_of(cls, thread->class_for_native_layout(
                                        NativeLayoutId::Exception)))
            {
                return make_exception_object_with_string(
                    thread,
                    TValue<ClassObject>::from_oop(
                        thread->class_for_builtin_name(L"TypeError")),
                    L"exceptions must derive from BaseException");
            }

            return make_exception_object_no_args(
                thread, TValue<ClassObject>::from_oop(cls));
        }

        return make_exception_object_with_string(
            thread,
            TValue<ClassObject>::from_oop(
                thread->class_for_builtin_name(L"TypeError")),
            L"exceptions must derive from BaseException");
    }

    NOINLINE static Expected<void>
    set_exception_context(ThreadState *thread, TValue<Exception> raised,
                          Value context)
    {
        [[maybe_unused]] bool ok = CL_TRY(raised.extract()->set_own_property(
            thread, thread->dunder_name(DunderName::Context), context));
        assert(ok);
        return Expected<void>::ok();
    }

    NOINLINE INTERP_CC Value raise_unwind(PARAMS)
    {
        (void)thread->set_pending_exception_object(
            make_raise_exception_object(thread, accumulator));

        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE INTERP_CC Value raise_unwind_with_context(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::RaiseUnwindWithContext).format_info(Width);
        RegisterIndex context_reg = read_operand<layout, 0>(pc);
        TValue<Exception> raised =
            make_raise_exception_object(thread, accumulator);
        INTERP_TRY(set_exception_context(thread, raised, fp[context_reg]));
        (void)thread->set_pending_exception_object(raised);

        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE INTERP_CC Value raise_bare(PARAMS)
    {
        (void)thread->set_pending_builtin_exception_string(
            L"RuntimeError", L"No active exception to reraise");

        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value overflow_path(PARAMS)
    {
        MUSTTAIL return raise_overflow_error(ARGS);
    }

    static ALWAYSINLINE int64_t floor_div_smi_values(int64_t left,
                                                     int64_t right)
    {
        int64_t quotient = left / right;
        int64_t remainder = left % right;
        if(remainder != 0 && ((remainder < 0) != (right < 0)))
        {
            quotient -= 1;
        }
        return quotient;
    }

    static ALWAYSINLINE int64_t modulo_smi_values(int64_t left, int64_t right)
    {
        int64_t remainder = left % right;
        if(remainder != 0 && ((remainder < 0) != (right < 0)))
        {
            remainder += right;
        }
        return remainder;
    }

    NOINLINE static INTERP_CC Value op_truediv_dispatch(PARAMS);
    NOINLINE static INTERP_CC Value op_floordiv_dispatch(PARAMS);
    NOINLINE static INTERP_CC Value op_floordiv_smi_dispatch(PARAMS);
    NOINLINE static INTERP_CC Value op_mod_dispatch(PARAMS);
    NOINLINE static INTERP_CC Value op_mod_smi_dispatch(PARAMS);

    NOINLINE static INTERP_CC Value op_floordiv(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;

        if(!unlikely(A_OR_B_NOT_SMI()))
        {
            int64_t left_int = a.get_smi();
            int64_t right_int = b.get_smi();
            if(unlikely(right_int == 0))
            {
                MUSTTAIL return zero_division_error(ARGS);
            }
            int64_t quotient = floor_div_smi_values(left_int, right_int);
            // The only out-of-range SMI quotient is value_smi_min / -1.
            if(unlikely(quotient == -value_smi_min))
            {
                MUSTTAIL return op_floordiv_dispatch(ARGS);
            }
            accumulator = Value::from_smi(quotient);
            COMPLETE();
        }

        MUSTTAIL return op_floordiv_dispatch(ARGS);
    }

    NOINLINE static INTERP_CC Value op_floordiv_smi(PARAMS)
    {
        START(4);
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));

        int64_t right_int = b.get_smi();
        if(!unlikely(A_NOT_SMI()))
        {
            int64_t left_int = a.get_smi();
            if(unlikely(right_int == 0))
            {
                MUSTTAIL return zero_division_error(ARGS);
            }
            int64_t quotient = floor_div_smi_values(left_int, right_int);
            // The only out-of-range SMI quotient is value_smi_min / -1.
            if(unlikely(quotient == -value_smi_min))
            {
                MUSTTAIL return op_floordiv_smi_dispatch(ARGS);
            }
            accumulator = Value::from_smi(quotient);
            COMPLETE();
        }

        MUSTTAIL return op_floordiv_smi_dispatch(ARGS);
    }

    NOINLINE static INTERP_CC Value op_mod(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;

        if(!unlikely(A_OR_B_NOT_SMI()))
        {
            int64_t left_int = a.get_smi();
            int64_t right_int = b.get_smi();
            if(unlikely(right_int == 0))
            {
                MUSTTAIL return zero_division_error(ARGS);
            }
            accumulator =
                Value::from_smi(modulo_smi_values(left_int, right_int));
            COMPLETE();
        }

        MUSTTAIL return op_mod_dispatch(ARGS);
    }

    NOINLINE static INTERP_CC Value op_mod_smi(PARAMS)
    {
        START(4);
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));

        int64_t right_int = b.get_smi();
        if(!unlikely(A_NOT_SMI()))
        {
            int64_t left_int = a.get_smi();
            if(unlikely(right_int == 0))
            {
                MUSTTAIL return zero_division_error(ARGS);
            }
            accumulator =
                Value::from_smi(modulo_smi_values(left_int, right_int));
            COMPLETE();
        }

        MUSTTAIL return op_mod_smi_dispatch(ARGS);
    }

    NOINLINE static INTERP_CC Value op_sqrt_type_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"sqrt() argument must be int or float");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_sqrt_domain_error(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"ValueError", L"math domain error");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

#if defined(__aarch64__)
    static ALWAYSINLINE DispatchTableEntry published_jit_entry(
        void *&dispatch, CodeObject *code_object, jit::JitCodeObject *jit_code)
    {
        if(jit_code != nullptr &&
           code_object->function_signature.n_parameters <=
               jit::MaxRegisterEntryParameters)
        {
            dispatch = reinterpret_cast<void *>(
                jit_code->entry().bits_for_indirect_target());
            return reinterpret_cast<DispatchTableEntry>(
                jit_code->interpreter_tail_entry_thunk()
                    .bits_for_indirect_target());
        }
        return nullptr;
    }

    [[maybe_unused]] NOINLINE static INTERP_CC Value
    op_compile_and_publish_jit_slow(PARAMS)
    {
        {
            auto compilation = jit::compile_jit_code(*thread, *code_object);
            if(compilation)
            {
                code_object->publish_jit_code(compilation.value());
            }
        }
        if(DispatchTableEntry entry = published_jit_entry(
               dispatch, code_object, code_object->get_jit_code()))
        {
            MUSTTAIL return entry(ARGS);
        }
        START(0);
        COMPLETE();
    }
#endif

    static ALWAYSINLINE DispatchTableEntry invoke_function_at_new_fp(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object, TValue<Function> function,
        CodeObject *target_code_object, Value *new_fp, uint32_t instr_len)
    {
        assert(is_stack_frame_aligned(new_fp));
        const uint8_t *return_pc = pc + instr_len;

        initialize_frame_header(new_fp, fp, code_object, return_pc);

        accumulator = function.raw_value();

        target_code_object->clear_interpreter_parameter_padding(new_fp);
        fp = new_fp;
        code_object = target_code_object;
        pc = code_object->code.data();

#if defined(__aarch64__)
        jit::JitCodeObject *jit_code = code_object->get_jit_code();
        if constexpr(jit::JitTieringEnabled)
        {
            if(jit_code == nullptr && code_object->consume_jit_tiering_budget())
            {
                return op_compile_and_publish_jit_slow;
            }
        }

        return published_jit_entry(dispatch, code_object, jit_code);
#else
        return nullptr;
#endif
    }

    static ALWAYSINLINE uint32_t bound_positional_count(uint32_t n_args,
                                                        ReceiverBinding binding)
    {
        return n_args + (binding == ReceiverBinding::PrependCallable);
    }

    static ALWAYSINLINE Value call_receiver(Value callable,
                                            ReceiverBinding binding,
                                            Value existing_receiver)
    {
        if(binding == ReceiverBinding::PrependCallable)
        {
            assert(existing_receiver.is_not_present());
            return callable;
        }
        return existing_receiver;
    }

    struct PositionalCallArguments
    {
        // Arguments descend from first. A bound receiver is a separate source.
        Value *first;
        uint32_t count;
        Value receiver = Value::not_present();

        uint32_t size() const { return count + !receiver.is_not_present(); }
    };

    template <uint32_t Count> struct OperatorCallArguments
    {
        static_assert(Count <= 2);
        Value receiver;
        Value first = Value::not_present();
        Value second = Value::not_present();

        uint32_t size() const { return Count + !receiver.is_not_present(); }
    };

    static ALWAYSINLINE void
    copy_positional_arguments(Value *destination, PositionalCallArguments args,
                              uint32_t count)
    {
        if(count == 0)
        {
            return;
        }
        if(!args.receiver.is_not_present())
        {
            *destination-- = args.receiver;
            --count;
        }
        for(uint32_t i = 0; i < count; ++i)
        {
            destination[-int32_t(i)] = args.first[-int32_t(i)];
        }
    }

    template <uint32_t Count>
    static ALWAYSINLINE void
    copy_positional_arguments(Value *destination,
                              OperatorCallArguments<Count> args, uint32_t count)
    {
        if(count == 0)
        {
            return;
        }
        if(!args.receiver.is_not_present())
        {
            *destination-- = args.receiver;
            --count;
        }
        if constexpr(Count >= 1)
        {
            if(count >= 1)
            {
                destination[0] = args.first;
            }
        }
        if constexpr(Count == 2)
        {
            if(count == 2)
            {
                destination[-1] = args.second;
            }
        }
    }

    static ALWAYSINLINE void
    populate_function_call_cache(ThreadState *thread, CodeObject *owner,
                                 FunctionCallInlineCache &cache,
                                 const CallTargetDescriptor &target,
                                 uint32_t n_args, uint32_t n_bound_args)
    {
        if(owner != nullptr)
            ensure_write_barrier(thread, owner);
        cache.guard = target.guard;
        cache.function = target.function.extract();
        cache.code_object = cache.function->code_object.extract();
        cache.receiver_binding = target.receiver_binding;
        cache.n_args = n_args;
        cache.adaptation = function_call_adaptation_for_positional_call(
            target.function, n_bound_args);
    }

    [[nodiscard]] static Expected<void>
    build_and_populate_positional_call_cache(ThreadState *thread,
                                             CodeObject *owner,
                                             FunctionCallInlineCache &cache,
                                             const CallTargetDescriptor &target,
                                             uint32_t n_args)
    {
        uint32_t n_bound_args =
            bound_positional_count(n_args, target.receiver_binding);
        if(!target.function.extract()->accepts_positional_only_call_arity(
               n_bound_args))
        {
            return Expected<void>::raise_exception(
                thread, L"TypeError", L"wrong number of arguments");
        }
        populate_function_call_cache(thread, owner, cache, target, n_args,
                                     n_bound_args);
        return Expected<void>::ok();
    }

    static ALWAYSINLINE void
    populate_keyword_call_cache(KeywordCallInlineCache &cache,
                                const CallTargetDescriptor &target,
                                uint32_t n_pos_args, uint32_t n_kw_args,
                                uint32_t default_fill_start_slot,
                                std::unique_ptr<int32_t[]> keyword_dest_regs)
    {
        TValue<Function> fun = target.function;
        cache.guard = target.guard;
        cache.function = fun.extract();
        cache.code_object = cache.function->code_object.extract();
        cache.receiver_binding = target.receiver_binding;
        assert(n_pos_args <= UINT8_MAX);
        cache.n_pos_args = uint8_t(n_pos_args);
        assert(n_kw_args <= UINT8_MAX);
        cache.n_kw_args = uint8_t(n_kw_args);
        assert(default_fill_start_slot <= UINT16_MAX);
        cache.default_fill_start_slot = uint16_t(default_fill_start_slot);
        if(fun.extract()->has_varargs() || fun.extract()->has_kwargs())
        {
            cache.adaptation = FunctionCallAdaptation::Full;
        }
        else if(fun.extract()->default_parameters.value().has_value())
        {
            cache.adaptation = FunctionCallAdaptation::Defaultable;
        }
        else if(is_fixed_arity_function(fun))
        {
            cache.adaptation = FunctionCallAdaptation::FixedArity;
        }
        else
        {
            cache.adaptation = FunctionCallAdaptation::Defaultable;
        }
        cache.keyword_dest_regs = std::move(keyword_dest_regs);
    }

    static uint32_t
    default_fill_start_slot_for_keyword_call(TValue<Function> fun,
                                             uint32_t n_pos_args)
    {
        uint32_t first_default_slot =
            fun.extract()->call_signature.function.first_default_slot;
        return n_pos_args > first_default_slot ? n_pos_args
                                               : first_default_slot;
    }

    static Expected<void> build_and_populate_keyword_call_cache(
        ThreadState *thread, CodeObject *owner, KeywordCallInlineCache &cache,
        const CallTargetDescriptor &target, Value keyword_names_value,
        uint32_t n_pos_args, uint32_t n_kw_args)
    {
        KeywordCallInlineCache candidate;
        TValue<Function> fun = target.function;
        Function *function = fun.extract();
        FunctionSignature signature = function->call_signature.function;
        uint32_t n_bound_pos_args =
            bound_positional_count(n_pos_args, target.receiver_binding);
        if(n_bound_pos_args > signature.n_positional_parameters &&
           !signature.has_varargs())
        {
            return Expected<void>::raise_exception(
                thread, L"TypeError", L"wrong number of arguments");
        }

        TValue<Tuple> keyword_names =
            TValue<Tuple>::from_value_assumed(keyword_names_value);
        assert(keyword_names.extract()->size() == n_kw_args);

        absl::InlinedVector<bool, 16> filled(signature.n_parameters, false);
        uint32_t n_filled_by_position =
            std::min(n_bound_pos_args, signature.n_positional_parameters);
        for(uint32_t idx = 0; idx < n_filled_by_position; ++idx)
        {
            filled[idx] = true;
        }

        std::unique_ptr<int32_t[]> keyword_dest_regs =
            std::make_unique<int32_t[]>(n_kw_args);
        CodeObject *target_code_object = function->code_object.extract();
        FunctionKeywordRemap &remap =
            target_code_object->function_keyword_remap;
        for(uint32_t kw_idx = 0; kw_idx < n_kw_args; ++kw_idx)
        {
            Value keyword_name =
                keyword_names.extract()->item_unchecked(kw_idx);
            for(uint32_t prev_idx = 0; prev_idx < kw_idx; ++prev_idx)
            {
                if(keyword_names.extract()->item_unchecked(prev_idx) ==
                   keyword_name)
                {
                    return Expected<void>::raise_exception(
                        thread, L"TypeError", L"invalid keyword argument");
                }
            }

            bool found = false;
            uint16_t parameter_idx = 0;
            for(size_t remap_idx = 0; remap_idx < remap.size(); ++remap_idx)
            {
                if(remap.name_at(remap_idx) == keyword_name)
                {
                    found = true;
                    parameter_idx = remap.parameter_index_at(remap_idx);
                    break;
                }
            }
            if(!found || parameter_idx >= signature.n_parameters)
            {
                if(!signature.has_kwargs())
                {
                    return Expected<void>::raise_exception(
                        thread, L"TypeError", L"invalid keyword argument");
                }
                keyword_dest_regs[kw_idx] = KeywordDestKwargsDict;
                continue;
            }
            if(filled[parameter_idx])
            {
                return Expected<void>::raise_exception(
                    thread, L"TypeError", L"invalid keyword argument");
            }

            filled[parameter_idx] = true;
            keyword_dest_regs[kw_idx] =
                target_code_object->frame_offset_for_register(parameter_idx);
            assert(keyword_dest_regs[kw_idx] != KeywordDestKwargsDict);
        }

        for(uint32_t parameter_idx = 0; parameter_idx < signature.n_parameters;
            ++parameter_idx)
        {
            if(signature.has_varargs() &&
               parameter_idx == signature.n_positional_parameters)
            {
                continue;
            }
            if(signature.has_kwargs() &&
               parameter_idx == signature.n_parameters - 1)
            {
                continue;
            }
            if(filled[parameter_idx])
            {
                continue;
            }
            if(!function->has_default_for_parameter(parameter_idx))
            {
                return Expected<void>::raise_exception(
                    thread, L"TypeError", L"wrong number of arguments");
            }
        }

        uint32_t default_fill_start_slot =
            default_fill_start_slot_for_keyword_call(fun, n_filled_by_position);
        populate_keyword_call_cache(candidate, target, n_pos_args, n_kw_args,
                                    default_fill_start_slot,
                                    std::move(keyword_dest_regs));
        if(owner != nullptr)
            ensure_write_barrier(thread, owner);
        cache = std::move(candidate);
        return Expected<void>::ok();
    }

    static ALWAYSINLINE void
    initialize_default_parameters_from_slot(Value *new_fp, TValue<Function> fun,
                                            uint32_t default_fill_start_slot)
    {
        Optional<TValue<Tuple>> maybe_defaults =
            fun.extract()->default_parameters.value();
        assert(maybe_defaults.has_value());
        TValue<Tuple> defaults = maybe_defaults.value();
        CodeObject *target_code_object = fun.extract()->code_object.extract();
        uint32_t first_default_slot =
            fun.extract()->call_signature.function.first_default_slot;
        uint32_t default_end_slot =
            first_default_slot + uint32_t(defaults.extract()->size());
        if(default_fill_start_slot < first_default_slot)
        {
            default_fill_start_slot = first_default_slot;
        }
        if(likely(default_fill_start_slot >= default_end_slot))
        {
            return;
        }
        for(uint32_t param_idx = default_fill_start_slot;
            param_idx < default_end_slot; ++param_idx)
        {
            uint32_t default_idx = param_idx - first_default_slot;
            assert(default_idx < defaults.extract()->size());
            new_fp[target_code_object->frame_offset_for_register(param_idx)] =
                defaults.extract()->item_unchecked(default_idx);
        }
    }

    static ALWAYSINLINE void
    initialize_missing_default_arguments(Value *new_fp, TValue<Function> fun,
                                         uint32_t n_args)
    {
        uint32_t n_supplied_positional_args =
            n_args < fun.extract()
                         ->call_signature.function.n_positional_parameters
                ? n_args
                : fun.extract()
                      ->call_signature.function.n_positional_parameters;
        initialize_default_parameters_from_slot(new_fp, fun,
                                                n_supplied_positional_args);
    }

    static ALWAYSINLINE TValue<Tuple>
    make_varargs_argument(ThreadState *thread, PositionalCallArguments args,
                          uint32_t n_fixed_args)
    {
        if(n_fixed_args == args.size())
        {
            return thread->make_object_value<Tuple>(size_t(0));
        }
        if(args.receiver.is_not_present())
        {
            return Tuple::from_frame_arguments(thread,
                                               args.first - n_fixed_args, 0,
                                               args.count - n_fixed_args);
        }
        if(n_fixed_args != 0)
        {
            uint32_t from_span = n_fixed_args - 1;
            return Tuple::from_frame_arguments(thread, args.first - from_span,
                                               0, args.count - from_span);
        }

        TValue<Tuple> tuple = thread->make_object_value<Tuple>(args.size());
        tuple.extract()->initialize_item_unchecked(thread, 0, args.receiver);
        for(uint32_t i = 0; i < args.count; ++i)
        {
            tuple.extract()->initialize_item_unchecked(thread, i + 1,
                                                       args.first[-int32_t(i)]);
        }
        return tuple;
    }

    template <uint32_t Count>
    static NOINLINE TValue<Tuple>
    make_operator_varargs_argument(ThreadState *thread, Value receiver,
                                   Value first, Value second,
                                   uint32_t n_fixed_args)
    {
        const bool has_receiver = !receiver.is_not_present();
        uint32_t index = Count + has_receiver - n_fixed_args;
        TValue<Tuple> tuple = thread->make_object_value<Tuple>(index);
        if constexpr(Count == 2)
        {
            if(index > 0)
            {
                tuple.extract()->initialize_item_unchecked(thread, --index,
                                                           second);
            }
        }
        if constexpr(Count >= 1)
        {
            if(index > 0)
            {
                tuple.extract()->initialize_item_unchecked(thread, --index,
                                                           first);
            }
        }
        if(index > 0)
        {
            tuple.extract()->initialize_item_unchecked(thread, --index,
                                                       receiver);
        }
        return tuple;
    }

    template <uint32_t Count>
    static ALWAYSINLINE TValue<Tuple>
    make_varargs_argument(ThreadState *thread,
                          OperatorCallArguments<Count> args,
                          uint32_t n_fixed_args)
    {
        return make_operator_varargs_argument<Count>(
            thread, args.receiver, args.first, args.second, n_fixed_args);
    }

    static ALWAYSINLINE void store_varargs_argument(Value *new_fp,
                                                    TValue<Function> fun,
                                                    TValue<Tuple> varargs_tuple)
    {
        uint32_t n_positional_parameters =
            fun.extract()->call_signature.function.n_positional_parameters;
        CodeObject *target_code_object = fun.extract()->code_object.extract();
        new_fp[target_code_object->frame_offset_for_register(
            n_positional_parameters)] = varargs_tuple.raw_value();
    }

    static ALWAYSINLINE uint32_t kwargs_parameter_idx(TValue<Function> fun)
    {
        assert(fun.extract()->has_kwargs());
        return fun.extract()->call_signature.function.n_parameters - 1;
    }

    static ALWAYSINLINE TValue<Dict> make_kwargs_argument(ThreadState *thread)
    {
        return thread->make_object_value<Dict>(thread);
    }

    static ALWAYSINLINE void store_kwargs_argument(Value *new_fp,
                                                   TValue<Function> fun,
                                                   TValue<Dict> kwargs_dict)
    {
        CodeObject *target_code_object = fun.extract()->code_object.extract();
        new_fp[target_code_object->frame_offset_for_register(
            kwargs_parameter_idx(fun))] = kwargs_dict.raw_value();
    }

    static ALWAYSINLINE void enter_code_object_frame_from_prepared_args(
        Value *&fp, const uint8_t *&pc, CodeObject *&code_object,
        CodeObject *target_code_object, int32_t first_arg_reg,
        uint32_t instr_len)
    {
        Value *caller_low = code_object->interpreter_frame_low(fp);
        Value *new_fp =
            target_code_object->interpreter_frame_pointer(caller_low);
        uint32_t n_args = target_code_object->function_signature.n_parameters;
        copy_positional_arguments(caller_low - 1, {fp + first_arg_reg, n_args},
                                  n_args);
        target_code_object->clear_interpreter_parameter_padding(new_fp);
        assert(is_stack_frame_aligned(new_fp));
        pc += instr_len;
        initialize_frame_header(new_fp, fp, code_object, pc);

        fp = new_fp;
        code_object = target_code_object;
        pc = code_object->code.data();
    }

    template <typename Arguments = PositionalCallArguments>
    static ALWAYSINLINE DispatchTableEntry
    enter_function_frame_from_positional_args(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object, TValue<Function> fun,
        Arguments args, uint32_t instr_len, FunctionCallAdaptation adaptation)
    {
        CodeObject *target_code_object = fun.extract()->code_object.extract();
        Value *caller_low = code_object->interpreter_frame_low(fp);
        Value *new_fp =
            target_code_object->interpreter_frame_pointer(caller_low);
        uint32_t n_positional = std::min<uint32_t>(
            args.size(),
            fun.extract()->call_signature.function.n_positional_parameters);

        if(unlikely(adaptation == FunctionCallAdaptation::Full))
        {
            Tuple *varargs = nullptr;
            Dict *kwargs = nullptr;
            if(fun.extract()->has_varargs())
            {
                varargs =
                    make_varargs_argument(thread, args, n_positional).extract();
            }
            if(fun.extract()->has_kwargs())
            {
                kwargs = make_kwargs_argument(thread).extract();
            }
            if(fun.extract()->default_parameters.value().has_value())
            {
                initialize_missing_default_arguments(new_fp, fun, n_positional);
            }
            if(varargs != nullptr)
            {
                store_varargs_argument(new_fp, fun,
                                       TValue<Tuple>::from_oop(varargs));
            }
            if(kwargs != nullptr)
            {
                store_kwargs_argument(new_fp, fun,
                                      TValue<Dict>::from_oop(kwargs));
            }
        }
        else if(adaptation == FunctionCallAdaptation::Defaultable)
        {
            initialize_missing_default_arguments(new_fp, fun, n_positional);
        }
        copy_positional_arguments(caller_low - 1, args, n_positional);
        return invoke_function_at_new_fp(accumulator, thread, fp, pc, dispatch,
                                         code_object, fun, target_code_object,
                                         new_fp, instr_len);
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_fixed_positional_call_from_cache(Value &accumulator,
                                           ThreadState *thread, Value *&fp,
                                           const uint8_t *&pc, void *&dispatch,
                                           CodeObject *&code_object,
                                           FunctionCallInlineCache &cache,
                                           PositionalCallArguments args,
                                           uint32_t instr_len)
    {
        assert(cache.adaptation == FunctionCallAdaptation::FixedArity);
        TValue<Function> function = TValue<Function>::from_oop(cache.function);
        CodeObject *target_code_object = cache.code_object;
        assert(target_code_object == function.extract()->code_object.extract());
        Value *caller_low = code_object->interpreter_frame_low(fp);
        Value *new_fp =
            target_code_object->interpreter_frame_pointer(caller_low);
        copy_positional_arguments(caller_low - 1, args, args.size());
        return invoke_function_at_new_fp(accumulator, thread, fp, pc, dispatch,
                                         code_object, function,
                                         target_code_object, new_fp, instr_len);
    }

    static ALWAYSINLINE DispatchTableEntry enter_positional_call_from_cache(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        FunctionCallInlineCache &cache, PositionalCallArguments args,
        uint32_t instr_len)
    {
        if(likely(cache.adaptation == FunctionCallAdaptation::FixedArity))
        {
            return enter_fixed_positional_call_from_cache(
                accumulator, thread, fp, pc, dispatch, code_object, cache, args,
                instr_len);
        }

        TValue<Function> function = TValue<Function>::from_oop(cache.function);
        return enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object, function, args,
            instr_len, cache.adaptation);
    }

    [[nodiscard]] static Expected<DispatchTableEntry>
    enter_resolved_positional_call(ThreadState *thread, Value *&fp,
                                   const uint8_t *&pc, void *&dispatch,
                                   CodeObject *&code_object, Value &accumulator,
                                   TValue<Function> function,
                                   PositionalCallArguments args,
                                   uint32_t instr_len)
    {
        FunctionCallInlineCache local_cache;
        CL_TRY(build_and_populate_positional_call_cache(
            thread, nullptr, local_cache, CallTargetDescriptor{function, {}},
            args.size()));
        return Expected<DispatchTableEntry>::ok(
            enter_positional_call_from_cache(accumulator, thread, fp, pc,
                                             dispatch, code_object, local_cache,
                                             args, instr_len));
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_function_frame_from_keyword_args(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        KeywordCallInlineCache &cache, PositionalCallArguments args,
        int32_t first_kw_value_reg, uint32_t n_kw_args,
        uint8_t keyword_names_idx, uint32_t instr_len)
    {
        TValue<Function> fun = TValue<Function>::from_oop(cache.function);
        Value *caller_low = code_object->interpreter_frame_low(fp);
        Value *new_fp =
            cache.code_object->interpreter_frame_pointer(caller_low);
        uint32_t n_positional = std::min<uint32_t>(
            args.size(),
            fun.extract()->call_signature.function.n_positional_parameters);

        Tuple *varargs = nullptr;
        Dict *kwargs = nullptr;
        assert(n_kw_args == 0 || cache.keyword_dest_regs != nullptr);
        if(unlikely(cache.adaptation == FunctionCallAdaptation::Full))
        {
            if(fun.extract()->has_varargs())
            {
                varargs =
                    make_varargs_argument(thread, args, n_positional).extract();
            }
            if(fun.extract()->has_kwargs())
            {
                kwargs = make_kwargs_argument(thread).extract();
                TValue<Tuple> names = TValue<Tuple>::from_value_assumed(
                    code_object->constant_table[keyword_names_idx].value());
                assert(names.extract()->size() == n_kw_args);
                for(uint32_t idx = 0; idx < n_kw_args; ++idx)
                {
                    if(cache.keyword_dest_regs[idx] == KeywordDestKwargsDict)
                    {
                        kwargs->string_keyed_insert(
                            thread,
                            TValue<String>::from_value_unchecked(
                                names.extract()->item_unchecked(idx)),
                            fp[first_kw_value_reg - int32_t(idx)]);
                    }
                }
            }
        }
        if(cache.adaptation != FunctionCallAdaptation::FixedArity &&
           fun.extract()->default_parameters.value().has_value())
        {
            initialize_default_parameters_from_slot(
                new_fp, fun, cache.default_fill_start_slot);
        }
        if(varargs != nullptr)
        {
            store_varargs_argument(new_fp, fun,
                                   TValue<Tuple>::from_oop(varargs));
        }
        if(kwargs != nullptr)
        {
            store_kwargs_argument(new_fp, fun, TValue<Dict>::from_oop(kwargs));
        }
        copy_positional_arguments(caller_low - 1, args, n_positional);
        for(uint32_t idx = 0; idx < n_kw_args; ++idx)
        {
            int32_t dest = cache.keyword_dest_regs[idx];
            if(dest != KeywordDestKwargsDict)
            {
                new_fp[dest] = fp[first_kw_value_reg - int32_t(idx)];
            }
        }

        return invoke_function_at_new_fp(accumulator, thread, fp, pc, dispatch,
                                         code_object, fun, cache.code_object,
                                         new_fp, instr_len);
    }

    static void populate_expanded_call_cache(ThreadState *thread,
                                             CodeObject *owner,
                                             ExpandedCallInlineCache &cache,
                                             const CallTargetDescriptor &target)
    {
        const FunctionSignature signature =
            target.function.extract()->call_signature.function;
        if(owner != nullptr)
            ensure_write_barrier(thread, owner);
        cache.guard = target.guard;
        cache.function = target.function.extract();
        cache.receiver_binding = target.receiver_binding;
        cache.binding_plan.reset();
        cache.mode = signature.has_varargs() && signature.has_kwargs() &&
                             signature.n_positional_parameters == 0 &&
                             signature.n_kwonly_parameters == 0
                         ? ExpandedCallMode::PureCollector
                         : ExpandedCallMode::General;
    }

    static void install_expanded_call_binding_plan(
        ThreadState *thread, CodeObject *owner, ExpandedCallInlineCache &cache,
        std::unique_ptr<ExpandedCallCachedPlan> plan)
    {
        ensure_write_barrier(thread, owner);
        cache.binding_plan = std::move(plan);
    }

    enum class ExpandedCallCacheUse
    {
        CallSite,
        Temporary,
    };

    template <ExpandedCallCacheUse CacheUse>
    static Expected<void> enter_function_frame_from_expanded_args(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        ExpandedCallInlineCache &cache,
        ExpandedCallPositionalArguments positional, TValue<Dict> keywords,
        uint32_t instr_len, DispatchTableEntry &jit_entry)
    {
        if(unlikely(keywords.extract()->get_shape() !=
                    thread->get_exact_dict_string_key_shape()))
        {
            return Expected<void>::raise_exception(thread, L"TypeError",
                                                   L"keywords must be strings");
        }

        // Keep the target and receiver alive through collector allocation.
        StackRoot<TValue<Function>> function(
            thread, TValue<Function>::from_oop(cache.function));
        ExpandedCallMode mode = cache.mode;
        CodeObject *target_code = function.extract()->code_object.extract();
        Value *caller_low = code_object->interpreter_frame_low(fp);
        Value *new_fp = target_code->interpreter_frame_pointer(caller_low);
        StackRoot<Value> live_prefix(thread, positional.prefix);
        if(mode == ExpandedCallMode::PureCollector && !positional.has_prefix())
        {
            new_fp[target_code->frame_offset_for_register(0)] =
                positional.tuple.raw_value();
            new_fp[target_code->frame_offset_for_register(1)] =
                keywords.raw_value();
        }
        else if(CacheUse == ExpandedCallCacheUse::CallSite &&
                cache.binding_plan != nullptr &&
                expanded_call_cached_plan_matches(thread, *cache.binding_plan,
                                                  uint32_t(positional.size()),
                                                  keywords))
        {
            apply_expanded_call_binding_plan(thread, function.value(),
                                             positional, keywords,
                                             cache.binding_plan->plan, new_fp);
        }
        else
        {
            ExpandedCallBindingPlan plan =
                CL_TRY(build_expanded_call_binding_plan(
                    thread, function.value(), uint32_t(positional.size()),
                    keywords));
            const ExpandedCallBindingPlan *binding_plan = &plan;
            if constexpr(CacheUse == ExpandedCallCacheUse::CallSite)
            {
                assert(cache.guard.kind != CallTargetGuardKind::Empty);
                install_expanded_call_binding_plan(
                    thread, code_object, cache,
                    make_expanded_call_cache_entry(thread,
                                                   uint32_t(positional.size()),
                                                   keywords, std::move(plan)));
                binding_plan = &cache.binding_plan->plan;
            }
            apply_expanded_call_binding_plan(thread, function.value(),
                                             positional, keywords,
                                             *binding_plan, new_fp);
        }
        jit_entry = invoke_function_at_new_fp(
            accumulator, thread, fp, pc, dispatch, code_object,
            function.value(), target_code, new_fp, instr_len);
        return Expected<void>::ok();
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_entry_for_pc(void *dispatch, const uint8_t *pc)
    {
        return reinterpret_cast<DispatchTable *>(dispatch)->table[pc[0]];
    }

    static ALWAYSINLINE void
    resolve_operator_pending_exception(ThreadState *thread, Value *&fp,
                                       const uint8_t *&pc,
                                       CodeObject *&code_object)
    {
        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
    }

    static ALWAYSINLINE const uint8_t *
    binary_operator_pc_for_retry(const uint8_t *continuation_pc)
    {
        constexpr auto distance =
            bytecode_format_info(
                BytecodeFormat::RegisterOperatorCacheWithContinuation)
                .continuation_offset;
        static_assert(distance ==
                      bytecode_format_info(
                          BytecodeFormat::SmiOperatorCacheWithContinuation)
                          .continuation_offset);
        return continuation_pc - distance;
    }

    static ALWAYSINLINE bool
    binary_operator_uses_immediate(const uint8_t *operator_pc)
    {
        return bytecode_info(Bytecode(operator_pc[0])).format ==
               BytecodeFormat::SmiOperatorCacheWithContinuation;
    }

    static ALWAYSINLINE void save_binary_operator_continuation(
        Value *fp, CodeObject *code_object, const uint8_t *continuation_pc,
        uint32_t resume_index, Value operand0, Value operand1)
    {
        if(Bytecode(continuation_pc[0]) ==
           Bytecode::CheckOperatorNotImplemented)
        {
            Value operand = binary_operator_uses_immediate(
                                binary_operator_pc_for_retry(continuation_pc))
                                ? operand0
                                : operand1;
            setup_operator_continuation_prefix(
                continuation_slots(fp, code_object), resume_index, operand);
        }
    }

    static ALWAYSINLINE void
    save_ternary_operator_continuation(Value *fp, CodeObject *code_object,
                                       const uint8_t *continuation_pc,
                                       uint32_t resume_index, Value operand2)
    {
        if(Bytecode(continuation_pc[0]) ==
           Bytecode::CheckTernaryOperatorNotImplemented)
        {
            setup_operator_continuation_prefix(
                continuation_slots(fp, code_object), resume_index, operand2);
        }
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_binary_operator_untrusted_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorWalkDescriptor &descriptor, Value operand0,
        Value operand1, const uint8_t *continuation_pc)
    {
        const OperatorInlineCache &entry = descriptor.cache_entry;
        assert(entry.function != nullptr);
        assert(entry.n_args == 1 || entry.n_args == 2);

        save_binary_operator_continuation(fp, code_object, continuation_pc,
                                          descriptor.resume_index, operand0,
                                          operand1);
        bool reflected = operator_step_action_is_reflected(descriptor.action);
        Value other = reflected ? operand0 : operand1;
        Value self = entry.has_self ? (reflected ? operand1 : operand0)
                                    : Value::not_present();

        assert(continuation_pc >= pc);
        uint32_t continuation_instr_len = uint32_t(continuation_pc - pc);
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(entry.function),
                OperatorCallArguments<1>{self, other}, continuation_instr_len,
                entry.adaptation);
        return jit_entry != nullptr ? jit_entry
                                    : dispatch_entry_for_pc(dispatch, pc);
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_cached_binary_operator_untrusted_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorInlineCache &entry, Value operand0, Value operand1,
        const uint8_t *continuation_pc)
    {
        assert(entry.function != nullptr);
        assert(entry.n_args == 1 || entry.n_args == 2);
        assert(entry.resume_index != UINT32_MAX);

        save_binary_operator_continuation(fp, code_object, continuation_pc,
                                          entry.resume_index, operand0,
                                          operand1);
        bool reflected = entry.reflected_untrusted_call;
        Value other = reflected ? operand0 : operand1;
        Value self = entry.has_self ? (reflected ? operand1 : operand0)
                                    : Value::not_present();

        assert(continuation_pc >= pc);
        uint32_t continuation_instr_len = uint32_t(continuation_pc - pc);
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(entry.function),
                OperatorCallArguments<1>{self, other}, continuation_instr_len,
                entry.adaptation);
        return jit_entry != nullptr ? jit_entry
                                    : dispatch_entry_for_pc(dispatch, pc);
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_membership_operator_untrusted_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorInlineCache &entry, Value container, Value needle,
        const uint8_t *next_pc)
    {
        assert(entry.function != nullptr);
        assert(entry.n_args == 2);

        assert(next_pc >= pc);
        uint32_t instr_len = uint32_t(next_pc - pc);
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(entry.function),
                OperatorCallArguments<2>{Value::not_present(), container,
                                         needle},
                instr_len, entry.adaptation);
        return jit_entry != nullptr ? jit_entry
                                    : dispatch_entry_for_pc(dispatch, pc);
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_ternary_operator_untrusted_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorWalkDescriptor &descriptor, Value operand0,
        Value operand1, Value operand2, const uint8_t *continuation_pc)
    {
        const OperatorInlineCache &entry = descriptor.cache_entry;
        assert(entry.function != nullptr);
        assert(entry.n_args == 2 || entry.n_args == 3);

        save_ternary_operator_continuation(fp, code_object, continuation_pc,
                                           descriptor.resume_index, operand2);
        bool reflected = operator_step_action_is_reflected(descriptor.action);
        Value other = reflected ? operand0 : operand1;
        Value self = entry.has_self ? (reflected ? operand1 : operand0)
                                    : Value::not_present();

        assert(continuation_pc >= pc);
        uint32_t continuation_instr_len = uint32_t(continuation_pc - pc);
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(entry.function),
                OperatorCallArguments<2>{self, other, operand2},
                continuation_instr_len, entry.adaptation);
        return jit_entry != nullptr ? jit_entry
                                    : dispatch_entry_for_pc(dispatch, pc);
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_cached_ternary_operator_untrusted_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorInlineCache &entry, Value operand0, Value operand1,
        Value operand2, const uint8_t *continuation_pc)
    {
        assert(entry.function != nullptr);
        assert(entry.n_args == 2 || entry.n_args == 3);
        assert(entry.resume_index != UINT32_MAX);

        save_ternary_operator_continuation(fp, code_object, continuation_pc,
                                           entry.resume_index, operand2);
        bool reflected = entry.reflected_untrusted_call;
        Value other = reflected ? operand0 : operand1;
        Value self = entry.has_self ? (reflected ? operand1 : operand0)
                                    : Value::not_present();

        assert(continuation_pc >= pc);
        uint32_t continuation_instr_len = uint32_t(continuation_pc - pc);
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(entry.function),
                OperatorCallArguments<2>{self, other, operand2},
                continuation_instr_len, entry.adaptation);
        return jit_entry != nullptr ? jit_entry
                                    : dispatch_entry_for_pc(dispatch, pc);
    }

    static ALWAYSINLINE void
    install_operator_cache(ThreadState *thread, CodeObject *owner,
                           OperatorInlineCache &cache,
                           const OperatorInlineCache &entry)
    {
        ensure_write_barrier(thread, owner);
        cache = entry;
    }

    static ALWAYSINLINE void install_operator_cache_if_cacheable(
        ThreadState *thread, CodeObject *owner, OperatorInlineCache *cache,
        const OperatorWalkDescriptor &descriptor)
    {
        if(cache != nullptr &&
           descriptor.cache_entry.operand_lookup_validity_cells[0] != nullptr)
        {
            install_operator_cache(thread, owner, *cache,
                                   descriptor.cache_entry);
        }
    }

    static ALWAYSINLINE void
    normalize_membership_cache_entry(OperatorInlineCache &entry)
    {
        // Trusted handlers may specialize on the needle shape even though
        // method lookup and its validity belong only to the container.
        entry.operand_lookup_validity_cells[1] = nullptr;
        entry.reflected_untrusted_call = false;
    }

    static ALWAYSINLINE void install_membership_cache_if_cacheable(
        ThreadState *thread, CodeObject *owner, OperatorInlineCache *cache,
        OperatorWalkDescriptor &descriptor)
    {
        normalize_membership_cache_entry(descriptor.cache_entry);
        install_operator_cache_if_cacheable(thread, owner, cache, descriptor);
    }

    static ALWAYSINLINE DispatchTableEntry dispatch_binary_operator_walk_result(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator, Value operand0,
        Value operand1, const OperatorWalkDescriptor &descriptor,
        const uint8_t *continuation_pc, const uint8_t *next_pc,
        OperatorInlineCache *cache)
    {
        switch(descriptor.status)
        {
            case OperatorWalkStatus::CallUntrustedFunction:
                install_operator_cache_if_cacheable(thread, code_object, cache,
                                                    descriptor);
                return enter_binary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object,
                    descriptor, operand0, operand1, continuation_pc);

            case OperatorWalkStatus::CallTrustedHandler:
                {
                    install_operator_cache_if_cacheable(thread, code_object,
                                                        cache, descriptor);
                    publish_native_frame(thread, fp, code_object);
                    accumulator = descriptor.cache_entry.trusted_handler.binary(
                        thread, operand0, operand1);
                    assert(!accumulator.is_not_implemented_singleton());
                    if(unlikely(accumulator.is_exception_marker()))
                    {
                        resolve_operator_pending_exception(thread, fp, pc,
                                                           code_object);
                        return dispatch_entry_for_pc(dispatch, pc);
                    }
                    pc = next_pc;
                    return dispatch_entry_for_pc(dispatch, pc);
                }

            case OperatorWalkStatus::NativeResult:
                accumulator = descriptor.result;
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);

            case OperatorWalkStatus::PropagatePendingException:
                resolve_operator_pending_exception(thread, fp, pc, code_object);
                return dispatch_entry_for_pc(dispatch, pc);
        }

        __builtin_unreachable();
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_ternary_operator_walk_result(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator, Value operand0,
        Value operand1, Value operand2,
        const OperatorWalkDescriptor &descriptor,
        const uint8_t *continuation_pc, const uint8_t *next_pc,
        OperatorInlineCache *cache)
    {
        switch(descriptor.status)
        {
            case OperatorWalkStatus::CallUntrustedFunction:
                install_operator_cache_if_cacheable(thread, code_object, cache,
                                                    descriptor);
                return enter_ternary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object,
                    descriptor, operand0, operand1, operand2, continuation_pc);

            case OperatorWalkStatus::CallTrustedHandler:
                {
                    install_operator_cache_if_cacheable(thread, code_object,
                                                        cache, descriptor);
                    publish_native_frame(thread, fp, code_object);
                    accumulator =
                        descriptor.cache_entry.trusted_handler.ternary(
                            thread, operand0, operand1, operand2);
                    assert(!accumulator.is_not_implemented_singleton());
                    if(unlikely(accumulator.is_exception_marker()))
                    {
                        resolve_operator_pending_exception(thread, fp, pc,
                                                           code_object);
                        return dispatch_entry_for_pc(dispatch, pc);
                    }
                    pc = next_pc;
                    return dispatch_entry_for_pc(dispatch, pc);
                }

            case OperatorWalkStatus::NativeResult:
                accumulator = descriptor.result;
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);

            case OperatorWalkStatus::PropagatePendingException:
                resolve_operator_pending_exception(thread, fp, pc, code_object);
                return dispatch_entry_for_pc(dispatch, pc);
        }

        __builtin_unreachable();
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_unary_operator_untrusted_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorWalkDescriptor &descriptor, Value operand0,
        const uint8_t *next_pc)
    {
        const OperatorInlineCache &entry = descriptor.cache_entry;
        assert(entry.function != nullptr);
        assert(entry.n_args == 0 || entry.n_args == 1);

        Value self = Value::not_present();
        if(likely(entry.has_self))
        {
            self = operand0;
        }

        assert(next_pc >= pc);
        uint32_t instr_len = uint32_t(next_pc - pc);
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(entry.function),
                OperatorCallArguments<0>{self}, instr_len, entry.adaptation);
        return jit_entry != nullptr ? jit_entry
                                    : dispatch_entry_for_pc(dispatch, pc);
    }

    static ALWAYSINLINE DispatchTableEntry
    enter_cached_unary_operator_untrusted_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorInlineCache &entry, Value operand0,
        const uint8_t *next_pc)
    {
        assert(entry.function != nullptr);
        assert(entry.n_args == 0 || entry.n_args == 1);

        Value self = Value::not_present();
        if(likely(entry.has_self))
        {
            self = operand0;
        }

        assert(next_pc >= pc);
        uint32_t instr_len = uint32_t(next_pc - pc);
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(entry.function),
                OperatorCallArguments<0>{self}, instr_len, entry.adaptation);
        return jit_entry != nullptr ? jit_entry
                                    : dispatch_entry_for_pc(dispatch, pc);
    }

    static ALWAYSINLINE DispatchTableEntry dispatch_unary_operator_walk_result(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator, Value operand0,
        const OperatorWalkDescriptor &descriptor, const uint8_t *next_pc,
        OperatorInlineCache *cache)
    {
        switch(descriptor.status)
        {
            case OperatorWalkStatus::CallUntrustedFunction:
                install_operator_cache_if_cacheable(thread, code_object, cache,
                                                    descriptor);
                return enter_unary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object,
                    descriptor, operand0, next_pc);

            case OperatorWalkStatus::CallTrustedHandler:
                {
                    install_operator_cache_if_cacheable(thread, code_object,
                                                        cache, descriptor);
                    publish_native_frame(thread, fp, code_object);
                    accumulator = descriptor.cache_entry.trusted_handler.unary(
                        thread, operand0);
                    if(unlikely(accumulator.is_exception_marker()))
                    {
                        resolve_operator_pending_exception(thread, fp, pc,
                                                           code_object);
                        return dispatch_entry_for_pc(dispatch, pc);
                    }
                    pc = next_pc;
                    return dispatch_entry_for_pc(dispatch, pc);
                }

            case OperatorWalkStatus::NativeResult:
                accumulator = descriptor.result;
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);

            case OperatorWalkStatus::PropagatePendingException:
                resolve_operator_pending_exception(thread, fp, pc, code_object);
                return dispatch_entry_for_pc(dispatch, pc);
        }

        __builtin_unreachable();
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_membership_operator_walk_result(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator, Value container,
        Value needle, OperatorWalkDescriptor &descriptor,
        const uint8_t *next_pc, OperatorInlineCache *cache)
    {
        switch(descriptor.status)
        {
            case OperatorWalkStatus::CallUntrustedFunction:
                install_membership_cache_if_cacheable(thread, code_object,
                                                      cache, descriptor);
                return enter_membership_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object,
                    descriptor.cache_entry, container, needle, next_pc);

            case OperatorWalkStatus::CallTrustedHandler:
                {
                    install_membership_cache_if_cacheable(thread, code_object,
                                                          cache, descriptor);
                    publish_native_frame(thread, fp, code_object);
                    accumulator = descriptor.cache_entry.trusted_handler.binary(
                        thread, container, needle);
                    if(unlikely(accumulator.is_exception_marker()))
                    {
                        resolve_operator_pending_exception(thread, fp, pc,
                                                           code_object);
                        return dispatch_entry_for_pc(dispatch, pc);
                    }
                    pc = next_pc;
                    return dispatch_entry_for_pc(dispatch, pc);
                }

            case OperatorWalkStatus::NativeResult:
                accumulator = descriptor.result;
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);

            case OperatorWalkStatus::PropagatePendingException:
                resolve_operator_pending_exception(thread, fp, pc, code_object);
                return dispatch_entry_for_pc(dispatch, pc);
        }

        __builtin_unreachable();
    }

    static ALWAYSINLINE bool both_smi_or_bool(Value a, Value b)
    {
        return ((a.as.integer | b.as.integer) &
                value_not_smi_or_boolean_mask) == 0;
    }

    static ALWAYSINLINE int64_t smi_or_bool_comparison_value(Value value)
    {
        return value.as.integer & ~int64_t(value_boolean_tag);
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_cached_reflectable_binary_operator(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        OperatorDispatchTableId table_id, uint8_t cache_idx, Value operand0,
        Value operand1, const uint8_t *continuation_pc, const uint8_t *next_pc)
    {
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if(likely(cache.matches_reflectable_binary(operand0, operand1)))
        {
            if(!cache.trusted_handler.is_null())
            {
                publish_native_frame(thread, fp, code_object);
                accumulator =
                    cache.trusted_handler.binary(thread, operand0, operand1);
                assert(!accumulator.is_not_implemented_singleton());
                if(unlikely(accumulator.is_exception_marker()))
                {
                    resolve_operator_pending_exception(thread, fp, pc,
                                                       code_object);
                    return dispatch_entry_for_pc(dispatch, pc);
                }
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);
            }
            if(likely(cache.function != nullptr))
            {
                return enter_cached_binary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object, cache,
                    operand0, operand1, continuation_pc);
            }
        }

        const auto continuation_offset = continuation_pc - pc;
        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ContinueWalk>(
                thread, table_id, 0,
                OperatorCacheability::CacheableMaybeReflected, operand0,
                operand1, Value::not_present(),
                {fp, pc, code_object, accumulator});
        // The walk can re-enter managed code and rewrite our operand sources.
        if(binary_operator_uses_immediate(pc))
        {
            operand0 = accumulator;
            operand1 = Value::from_smi(int8_t(pc[1]));
        }
        else
        {
            operand0 = fp[int8_t(pc[1])];
            operand1 = accumulator;
        }
        return dispatch_binary_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator, operand0,
            operand1, descriptor, pc + continuation_offset, pc + next_offset,
            &cache);
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_cached_reflectable_ternary_operator(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        OperatorDispatchTableId table_id, uint8_t cache_idx, Value operand0,
        Value operand1, Value operand2, const uint8_t *continuation_pc,
        const uint8_t *next_pc)
    {
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if(likely(cache.matches_reflectable_ternary(operand0, operand1)))
        {
            if(!cache.trusted_handler.is_null())
            {
                publish_native_frame(thread, fp, code_object);
                accumulator = cache.trusted_handler.ternary(thread, operand0,
                                                            operand1, operand2);
                assert(!accumulator.is_not_implemented_singleton());
                if(unlikely(accumulator.is_exception_marker()))
                {
                    resolve_operator_pending_exception(thread, fp, pc,
                                                       code_object);
                    return dispatch_entry_for_pc(dispatch, pc);
                }
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);
            }
            if(likely(cache.function != nullptr))
            {
                return enter_cached_ternary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object, cache,
                    operand0, operand1, operand2, continuation_pc);
            }
        }

        const auto continuation_offset = continuation_pc - pc;
        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ContinueWalk>(
                thread, table_id, 0,
                OperatorCacheability::CacheableMaybeReflected, operand0,
                operand1, operand2, {fp, pc, code_object, accumulator});
        return dispatch_ternary_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator,
            fp[int8_t(pc[1])], fp[int8_t(pc[2])], accumulator, descriptor,
            pc + continuation_offset, pc + next_offset, &cache);
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_cached_direct_binary_operator(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        OperatorDispatchTableId table_id, uint8_t cache_idx, Value operand0,
        Value operand1, const uint8_t *next_pc)
    {
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if(likely(cache.matches_binary(operand0, operand1)))
        {
            if(!cache.trusted_handler.is_null())
            {
                publish_native_frame(thread, fp, code_object);
                accumulator =
                    cache.trusted_handler.binary(thread, operand0, operand1);
                if(unlikely(accumulator.is_exception_marker()))
                {
                    resolve_operator_pending_exception(thread, fp, pc,
                                                       code_object);
                    return dispatch_entry_for_pc(dispatch, pc);
                }
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);
            }
            if(likely(cache.function != nullptr))
            {
                return enter_cached_binary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object, cache,
                    operand0, operand1, next_pc);
            }
        }

        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ReturnValue>(
                thread, table_id, 0, OperatorCacheability::CacheableDirectOnly,
                operand0, operand1, Value::not_present(),
                {fp, pc, code_object, accumulator});
        return dispatch_binary_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator, operand0,
            operand1, descriptor, pc + next_offset, pc + next_offset, &cache);
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_cached_direct_ternary_operator(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        OperatorDispatchTableId table_id, uint8_t cache_idx, Value operand0,
        Value operand1, Value operand2, const uint8_t *next_pc)
    {
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if(likely(cache.matches_ternary(operand0, operand1)))
        {
            if(!cache.trusted_handler.is_null())
            {
                publish_native_frame(thread, fp, code_object);
                accumulator = cache.trusted_handler.ternary(thread, operand0,
                                                            operand1, operand2);
                if(unlikely(accumulator.is_exception_marker()))
                {
                    resolve_operator_pending_exception(thread, fp, pc,
                                                       code_object);
                    return dispatch_entry_for_pc(dispatch, pc);
                }
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);
            }
            if(likely(cache.function != nullptr))
            {
                return enter_cached_ternary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object, cache,
                    operand0, operand1, operand2, next_pc);
            }
        }

        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ReturnValue>(
                thread, table_id, 0, OperatorCacheability::CacheableDirectOnly,
                operand0, operand1, operand2,
                {fp, pc, code_object, accumulator});
        return dispatch_ternary_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator, operand0,
            operand1, operand2, descriptor, pc + next_offset, pc + next_offset,
            &cache);
    }

    static ALWAYSINLINE DispatchTableEntry dispatch_cached_unary_operator(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        OperatorDispatchTableId table_id, uint8_t cache_idx, Value operand0,
        const uint8_t *next_pc)
    {
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if(likely(cache.matches_unary(operand0)))
        {
            if(!cache.trusted_handler.is_null())
            {
                publish_native_frame(thread, fp, code_object);
                accumulator = cache.trusted_handler.unary(thread, operand0);
                if(unlikely(accumulator.is_exception_marker()))
                {
                    resolve_operator_pending_exception(thread, fp, pc,
                                                       code_object);
                    return dispatch_entry_for_pc(dispatch, pc);
                }
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);
            }
            if(likely(cache.function != nullptr))
            {
                return enter_cached_unary_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object, cache,
                    operand0, next_pc);
            }
        }

        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ReturnValue>(
                thread, table_id, 0, OperatorCacheability::CacheableDirectOnly,
                operand0, Value::not_present(), Value::not_present(),
                {fp, pc, code_object, accumulator});
        return dispatch_unary_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator, operand0,
            descriptor, pc + next_offset, &cache);
    }

    static ALWAYSINLINE DispatchTableEntry dispatch_cached_membership_operator(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator, uint8_t cache_idx,
        Value container, Value needle, const uint8_t *next_pc)
    {
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if(likely(cache.matches_binary(container, needle)))
        {
            if(!cache.trusted_handler.is_null())
            {
                publish_native_frame(thread, fp, code_object);
                accumulator =
                    cache.trusted_handler.binary(thread, container, needle);
                if(unlikely(accumulator.is_exception_marker()))
                {
                    resolve_operator_pending_exception(thread, fp, pc,
                                                       code_object);
                    return dispatch_entry_for_pc(dispatch, pc);
                }
                pc = next_pc;
                return dispatch_entry_for_pc(dispatch, pc);
            }
            if(likely(cache.function != nullptr))
            {
                return enter_membership_operator_untrusted_function(
                    accumulator, thread, fp, pc, dispatch, code_object, cache,
                    container, needle, next_pc);
            }
        }

        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ReturnValue>(
                thread, OperatorDispatchTableId::Contains, 0,
                OperatorCacheability::CacheableDirectOnly, container, needle,
                Value::not_present(), {fp, pc, code_object, accumulator});
        return dispatch_membership_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator, accumulator,
            fp[int8_t(pc[1])], descriptor, pc + next_offset, &cache);
    }

    static constexpr OperatorDispatchTableId
    binary_operator_table_for_retry(Bytecode opcode)
    {
        switch(opcode)
        {
#define OPERATOR_RETRY_PAIR(name)                                              \
    case Bytecode::name:                                                       \
        return OperatorDispatchTableId::name;                                  \
    case Bytecode::InPlace##name:                                              \
        return OperatorDispatchTableId::InPlace##name
#define OPERATOR_RETRY_PAIR_WITH_SMI(name)                                     \
    case Bytecode::name##Smi:                                                  \
        return OperatorDispatchTableId::name;                                  \
    case Bytecode::InPlace##name##Smi:                                         \
        return OperatorDispatchTableId::InPlace##name;                         \
        OPERATOR_RETRY_PAIR(name)

            OPERATOR_RETRY_PAIR_WITH_SMI(Add);
            OPERATOR_RETRY_PAIR_WITH_SMI(Sub);
            OPERATOR_RETRY_PAIR_WITH_SMI(Mul);
            OPERATOR_RETRY_PAIR(MatMul);
            OPERATOR_RETRY_PAIR(TrueDiv);
            OPERATOR_RETRY_PAIR_WITH_SMI(FloorDiv);
            OPERATOR_RETRY_PAIR_WITH_SMI(BinaryPow);
            OPERATOR_RETRY_PAIR_WITH_SMI(LShift);
            OPERATOR_RETRY_PAIR_WITH_SMI(RShift);
            OPERATOR_RETRY_PAIR_WITH_SMI(Mod);
            OPERATOR_RETRY_PAIR_WITH_SMI(Or);
            OPERATOR_RETRY_PAIR_WITH_SMI(And);
            OPERATOR_RETRY_PAIR_WITH_SMI(Xor);

#undef OPERATOR_RETRY_PAIR_WITH_SMI
#undef OPERATOR_RETRY_PAIR
            case Bytecode::TestEqual:
                return OperatorDispatchTableId::CompareEq;
            case Bytecode::TestNotEqual:
                return OperatorDispatchTableId::CompareNe;
            case Bytecode::TestLess:
                return OperatorDispatchTableId::CompareLt;
            case Bytecode::TestLessEqual:
                return OperatorDispatchTableId::CompareLe;
            case Bytecode::TestGreater:
                return OperatorDispatchTableId::CompareGt;
            case Bytecode::TestGreaterEqual:
                return OperatorDispatchTableId::CompareGe;
            default:
                assert(false &&
                       "expected a binary operator before its continuation");
                __builtin_unreachable();
        }
    }

    static ALWAYSINLINE std::array<Value, 2>
    read_binary_operator_retry_operands(Value *fp, CodeObject *code_object,
                                        const uint8_t *operator_pc)
    {
        Value saved_operand = continuation_slots(fp, code_object)[-1];
        if(binary_operator_uses_immediate(operator_pc))
        {
            return {saved_operand, Value::from_smi(int8_t(operator_pc[1]))};
        }
        return {fp[int8_t(operator_pc[1])], saved_operand};
    }

    static ALWAYSINLINE std::array<Value, 3>
    read_ternary_operator_retry_operands(Value *fp, CodeObject *code_object,
                                         const uint8_t *operator_pc)
    {
        return {fp[int8_t(operator_pc[1])], fp[int8_t(operator_pc[2])],
                continuation_slots(fp, code_object)[-1]};
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_binary_operator_from_continuation(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        const uint8_t *continuation_pc, const uint8_t *next_pc)
    {
        const uint8_t *operator_pc =
            binary_operator_pc_for_retry(continuation_pc);
        OperatorDispatchTableId table_id =
            binary_operator_table_for_retry(Bytecode(operator_pc[0]));
        Value *prefix = continuation_slots(fp, code_object);
        uint32_t resume_index = read_operator_continuation_resume_index(prefix);

        const auto [operand0, operand1] =
            read_binary_operator_retry_operands(fp, code_object, operator_pc);
        const auto operator_offset = operator_pc - pc;
        const auto continuation_offset = continuation_pc - pc;
        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ContinueWalk>(
                thread, table_id, resume_index,
                OperatorCacheability::Uncacheable, operand0, operand1,
                Value::not_present(), {fp, pc, code_object, accumulator});
        const auto [left, right] = read_binary_operator_retry_operands(
            fp, code_object, pc + operator_offset);
        return dispatch_binary_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator, left, right,
            descriptor, pc + continuation_offset, pc + next_offset, nullptr);
    }

    static ALWAYSINLINE DispatchTableEntry
    dispatch_ternary_operator_from_continuation(
        ThreadState *thread, Value *&fp, const uint8_t *&pc, void *&dispatch,
        CodeObject *&code_object, Value &accumulator,
        const uint8_t *continuation_pc, const uint8_t *next_pc)
    {
        constexpr auto distance =
            bytecode_format_info(
                BytecodeFormat::RegisterRegisterOperatorCacheWithContinuation)
                .continuation_offset;
        const uint8_t *operator_pc = continuation_pc - distance;
        assert(Bytecode(operator_pc[0]) == Bytecode::TernaryPow);
        constexpr auto table_id = OperatorDispatchTableId::TernaryPow;
        Value *prefix = continuation_slots(fp, code_object);
        uint32_t resume_index = read_operator_continuation_resume_index(prefix);

        const auto [operand0, operand1, operand2] =
            read_ternary_operator_retry_operands(fp, code_object, operator_pc);
        const auto operator_offset = operator_pc - pc;
        const auto continuation_offset = continuation_pc - pc;
        const auto next_offset = next_pc - pc;
        OperatorWalkDescriptor descriptor =
            walk_operator_table<NotImplementedPolicy::ContinueWalk>(
                thread, table_id, resume_index,
                OperatorCacheability::Uncacheable, operand0, operand1, operand2,
                {fp, pc, code_object, accumulator});
        const auto [left, right, modulus] =
            read_ternary_operator_retry_operands(fp, code_object,
                                                 pc + operator_offset);
        return dispatch_ternary_operator_walk_result(
            thread, fp, pc, dispatch, code_object, accumulator, left, right,
            modulus, descriptor, pc + continuation_offset, pc + next_offset,
            nullptr);
    }

    enum class AttributeLoadPlanStatus : uint8_t
    {
        Ready,
        Slow,
        RequiresDescriptorDispatch,
    };

    static ALWAYSINLINE Object *
    mutation_plan_storage_owner(Value receiver,
                                const AttributeMutationPlan &plan)
    {
        Object *storage_owner = plan.storage_owner;
        if(storage_owner == nullptr)
        {
            assert(receiver.is_ptr());
            storage_owner = receiver.get_ptr<Object>();
        }
        return storage_owner;
    }

    static ALWAYSINLINE AttributeLoadPlanStatus load_attr_from_plan_inline(
        Value receiver, const AttributeReadPlan &plan, Value &value_out)
    {
        switch(plan.kind)
        {
            case AttributeReadPlanKind::ConstantValue:
                value_out = plan.constant_or_getter;
                return AttributeLoadPlanStatus::Ready;

            case AttributeReadPlanKind::ReceiverSlot:
                {
                    if(unlikely(plan.storage_location.kind !=
                                StorageKind::Inline))
                    {
                        value_out =
                            read_plan_storage_owner(receiver, plan)
                                ->read_storage_location(plan.storage_location);
                        return AttributeLoadPlanStatus::Ready;
                    }
                    const Object *storage_owner =
                        read_plan_storage_owner(receiver, plan);
                    value_out =
                        storage_owner->inline_slot_base()[plan.storage_location
                                                              .physical_idx];
                    return AttributeLoadPlanStatus::Ready;
                }

            case AttributeReadPlanKind::BindFunctionReceiver:
            case AttributeReadPlanKind::DataDescriptorGet:
            case AttributeReadPlanKind::NonDataDescriptorGet:
            case AttributeReadPlanKind::StaticMethodGet:
            case AttributeReadPlanKind::ExactPropertyGet:
                value_out = Value::not_present();
                return AttributeLoadPlanStatus::RequiresDescriptorDispatch;
        }

        __builtin_unreachable();
    }

    static ALWAYSINLINE bool
    store_attr_from_plan_inline_fast(ThreadState *thread, Value receiver,
                                     const AttributeMutationPlan &plan,
                                     Value value)
    {
        if(unlikely(plan.kind != AttributeMutationPlanKind::StoreExisting))
        {
            return false;
        }
        Object *storage_owner = mutation_plan_storage_owner(receiver, plan);
        Shape *shape = storage_owner->get_shape();
        if(shape != nullptr && shape->has_flag(ShapeFlag::IsClassObject))
        {
            return false;
        }
        storage_owner->write_storage_location(thread, plan.storage_location(),
                                              value);
        return true;
    }

    static ALWAYSINLINE void
    store_attr_add_own_property_inline_fast(ThreadState *thread, Value receiver,
                                            const AttributeMutationPlan &plan,
                                            Value value)
    {
        assert(plan.is_add_own_property());
        assert(receiver.is_ptr());
        assert(plan.next_shape != nullptr);
        assert(plan.storage_kind == StorageKind::Inline);
        Object *object = receiver.get_ptr<Object>();
        object->set_shape(thread, plan.next_shape);
        object->write_empty_storage_location(thread, plan.storage_location(),
                                             value);
    }

    static ALWAYSINLINE void delete_attr_delete_own_property_inline_fast(
        ThreadState *thread, Value receiver, const AttributeMutationPlan &plan)
    {
        assert(plan.is_delete_own_property());
        assert(receiver.is_ptr());
        assert(plan.next_shape != nullptr);
        Object *object = receiver.get_ptr<Object>();
        object->set_shape(thread, plan.next_shape);
        object->write_storage_location(thread, plan.storage_location(),
                                       Value::not_present());
    }

    enum class AttributeReadMode : uint8_t
    {
        Value,
        Method,
    };

    template <AttributeReadMode Mode>
    static constexpr uint32_t attribute_read_length =
        bytecode_length(Mode == AttributeReadMode::Method ? Bytecode::LoadMethod
                                                          : Bytecode::LoadAttr);
    static constexpr uint32_t method_load_continuation_offset =
        bytecode_info(Bytecode::LoadMethod).format_info().continuation_offset;
    static_assert(method_load_continuation_offset ==
                  bytecode_length(Bytecode::LoadAttr));

    static ALWAYSINLINE int32_t method_pair_operand(const uint8_t *pc)
    {
        return int8_t(pc[method_load_continuation_offset + 1]);
    }

    static ALWAYSINLINE void write_method_pair(Value *fp, int32_t pair,
                                               Value callable, Value receiver)
    {
        fp[pair] = callable;
        fp[pair - 1] = receiver;
    }

    static ALWAYSINLINE bool
    splits_method_binding(const AttributeReadPlan &plan)
    {
        return plan.kind == AttributeReadPlanKind::BindFunctionReceiver ||
               plan.kind == AttributeReadPlanKind::StaticMethodGet;
    }

    static ALWAYSINLINE void
    write_split_method_pair(Value *fp, const uint8_t *pc, Value base,
                            const AttributeReadPlan &plan, Value selected)
    {
        if(plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
        {
            write_method_pair(fp, method_pair_operand(pc), selected, base);
            return;
        }

        assert(plan.kind == AttributeReadPlanKind::StaticMethodGet);
        write_method_pair(fp, method_pair_operand(pc),
                          native_cast<StaticMethod>(selected)->wrapped(),
                          Value::not_present());
    }

    [[nodiscard]] NOINLINE static Expected<DispatchTableEntry>
    enter_exact_property_fget(ThreadState *thread, Value *&fp,
                              const uint8_t *&pc, void *&dispatch,
                              CodeObject *&code_object, Value &accumulator,
                              Value getter, uint32_t instr_len)
    {
        auto cached_target = CL_TRY(resolve_call_target(thread, getter));
        ResolvedCallTarget target =
            cached_target
                ? ResolvedCallTarget{cached_target->function,
                                     call_receiver(
                                         getter,
                                         cached_target->receiver_binding,
                                         Value::not_present())}
                : CL_TRY(resolve_call_with_reentry(thread, fp, pc, code_object,
                                                   accumulator, getter));

        return enter_resolved_positional_call(
            thread, fp, pc, dispatch, code_object, accumulator, target.function,
            {fp + int8_t(pc[1]), 1, target.receiver}, instr_len);
    }

    NOINLINE static INTERP_CC Value op_load_attr_descriptor_hit(PARAMS)
    {
        constexpr uint32_t call_instr_len = bytecode_length(Bytecode::LoadAttr);
        Value receiver = fp[int8_t(pc[1])];
        const AttributeReadPlan &plan =
            code_object->inline_caches.attribute_read_caches[pc[3]].plan;
        assert(plan.path == AttributeReadPlanPath::InstanceClassChain);
        assert(plan.storage_owner != nullptr);

        Value descriptor =
            plan.storage_owner->read_storage_location(plan.storage_location);
        Value getter = plan.kind == AttributeReadPlanKind::ExactPropertyGet
                           ? native_cast<Property>(descriptor)->fget.raw_value()
                           : Value::None();
        DispatchTableEntry jit_entry;
        if(!getter.is_none())
        {
            INTERP_TRY(assign_dispatch_entry(
                enter_exact_property_fget(thread, fp, pc, dispatch, code_object,
                                          accumulator, getter, call_instr_len),
                jit_entry));
        }
        else
        {
            Value args[] = {Value::from_oop(thread->class_of_value(receiver)),
                            receiver, descriptor};
            jit_entry = enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_value_assumed(plan.constant_or_getter),
                {args + 2, 3}, call_instr_len, plan.adaptation);
        }
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <AttributeReadMode Mode>
    NOINLINE static INTERP_CC Value op_load_attr_cache_miss(PARAMS)
    {
        START(attribute_read_length<Mode>);
        int32_t reg = int8_t(pc[1]);
        uint8_t const_offset = pc[2];
        uint8_t cache_idx = pc[3];
        Value receiver = fp[reg];
        TValue<String> attr_name = TValue<String>::from_value_assumed(
            code_object->constant_table[const_offset].value());
        AttributeReadInlineCache &cache =
            code_object->inline_caches.attribute_read_caches[cache_idx];
        AttributeReadDescriptor descriptor =
            resolve_attr_value_read_descriptor(thread, receiver, attr_name);
        if(!descriptor.is_found())
        {
            MUSTTAIL return attribute_error(ARGS);
        }
        if constexpr(Mode == AttributeReadMode::Method)
        {
            if(splits_method_binding(descriptor.plan))
            {
                if(descriptor.is_cacheable())
                {
                    cache.populate(thread, code_object, receiver, descriptor);
                }
                write_split_method_pair(fp, pc, receiver, descriptor.plan,
                                        descriptor.lookup_value);
                COMPLETE();
            }
        }
        AttributeLoadPlanStatus plan_status =
            load_attr_from_plan_inline(receiver, descriptor.plan, accumulator);
        if(unlikely(plan_status == AttributeLoadPlanStatus::Slow))
        {
            accumulator = execute_attribute_read(*thread, receiver, descriptor);
            if(unlikely(accumulator.is_not_present()))
            {
                MUSTTAIL return attribute_error(ARGS);
            }
        }
        if(unlikely(plan_status ==
                    AttributeLoadPlanStatus::RequiresDescriptorDispatch))
        {
            if(descriptor.is_cacheable())
            {
                auto function = TValue<Function>::from_value_assumed(
                    descriptor.plan.constant_or_getter);
                if(!function.extract()->accepts_positional_only_call_arity(3))
                {
                    MUSTTAIL return wrong_arity_error(ARGS);
                }
                descriptor.plan.adaptation =
                    function_call_adaptation_for_positional_call(function, 3);
                cache.populate(thread, code_object, receiver, descriptor);
                MUSTTAIL return op_load_attr_descriptor_hit(ARGS);
            }

            if(descriptor.generic_getter.is_not_present())
            {
                DescriptorGetCall call =
                    prepare_descriptor_get_call(thread, receiver, descriptor);
                auto function =
                    TValue<Function>::from_value_assumed(call.getter);
                Value args[] = {call.owner, call.object, call.descriptor};
                // Preserve the managed return to FinishLoadMethod.
                DispatchTableEntry jit_entry;
                INTERP_TRY(assign_dispatch_entry(
                    enter_resolved_positional_call(
                        thread, fp, pc, dispatch, code_object, accumulator,
                        function, {args + 2, 3},
                        bytecode_length(Bytecode::LoadAttr)),
                    jit_entry));
                if(jit_entry != nullptr)
                {
                    MUSTTAIL return jit_entry(ARGS);
                }
                START(0);
                COMPLETE();
            }

            Value result = with_interpreter_reentry(
                thread, fp, pc, code_object, accumulator, [&] {
                    return execute_attribute_read(*thread, receiver,
                                                  descriptor);
                });
            if(unlikely(result.is_exception_marker()))
            {
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            accumulator = result;
            if constexpr(Mode == AttributeReadMode::Method)
            {
                write_method_pair(fp, method_pair_operand(pc), result,
                                  Value::not_present());
            }
            COMPLETE();
        }
        if constexpr(Mode == AttributeReadMode::Method)
        {
            if(unlikely(accumulator.is_not_present()))
            {
                MUSTTAIL return attribute_error(ARGS);
            }
            write_method_pair(fp, method_pair_operand(pc), accumulator,
                              Value::not_present());
        }
        if(descriptor.is_cacheable())
        {
            cache.populate(thread, code_object, receiver, descriptor);
        }
        COMPLETE();
    }

    [[nodiscard]] NOINLINE static Expected<void> invoke_descriptor_mutation(
        ThreadState *thread, Value *fp, const uint8_t *&pc,
        CodeObject *&code_object, Value &accumulator,
        const AttributeMutationPlan &plan, Value receiver)
    {
        return with_interpreter_reentry(
            thread, fp, pc, code_object, accumulator, [&]() -> Expected<void> {
                if(plan.kind == AttributeMutationPlanKind::ExactPropertySet)
                {
                    Value setter = native_cast<Property>(plan.descriptor)
                                       ->fset.raw_value();
                    if(has_native_layout<Function>(setter))
                    {
                        Value value = thread->call_clovervm_function(
                            TValue<Function>::from_value_assumed(setter),
                            receiver, accumulator);
                        if(value.is_exception_marker())
                        {
                            return Expected<void>::propagate_exception(thread);
                        }
                        return Expected<void>::ok();
                    }
                }
                return execute_descriptor_mutation(*thread, plan, receiver,
                                                   accumulator);
            });
    }

    NOINLINE static INTERP_CC Value op_store_attr_cached_slow(PARAMS);

    NOINLINE static INTERP_CC Value op_store_attr_cache_miss(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        uint8_t const_offset = pc[2];
        uint8_t cache_idx = pc[3];
        Value receiver = fp[reg];
        TValue<String> attr_name = TValue<String>::from_value_assumed(
            code_object->constant_table[const_offset].value());
        AttributeMutationInlineCache &cache =
            code_object->inline_caches.attribute_mutation_caches[cache_idx];
        AttributeWriteDescriptor descriptor =
            resolve_attr_write_descriptor(thread, receiver, attr_name);
        if(descriptor.is_found())
        {
            if(descriptor.plan.is_descriptor_set())
            {
                if(descriptor.is_cacheable())
                {
                    auto setter = TValue<Function>::from_value_assumed(
                        descriptor.plan.descriptor_hook);
                    if(!setter.extract()->accepts_positional_only_call_arity(3))
                    {
                        MUSTTAIL return wrong_arity_error(ARGS);
                    }
                    cache.populate(thread, code_object, receiver, descriptor);
                    MUSTTAIL return op_store_attr_cached_slow(ARGS);
                }
                INTERP_TRY(invoke_descriptor_mutation(
                    thread, fp, pc, code_object, accumulator, descriptor.plan,
                    receiver));
                COMPLETE();
            }
            if(descriptor.is_cacheable())
            {
                cache.populate(thread, code_object, receiver, descriptor);
            }
            bool stored = false;
            bool has_exception;
            {
                // Destroy the nontrivial Expected before either MUSTTAIL edge.
                Expected<bool> result = store_attr_from_plan(
                    thread, receiver, descriptor.plan, accumulator);
                has_exception = result.has_exception();
                if(!has_exception)
                {
                    stored = result.value();
                }
            }
            if(unlikely(has_exception))
            {
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            if(unlikely(!stored))
            {
                MUSTTAIL return attribute_assignment_error(ARGS);
            }
            COMPLETE();
        }
        if(descriptor.status == AttributeWriteStatus::NotFound &&
           receiver.is_ptr())
        {
            Object *receiver_object = receiver.get_ptr<Object>();
            Shape *receiver_shape = receiver_object->get_shape();
            if(attribute_cache_blockers_are_none(descriptor.cache_blockers) &&
               receiver_shape != nullptr &&
               !receiver_shape->has_flag(ShapeFlag::IsClassObject) &&
               receiver_shape->allows_attribute_add_delete())
            {
                Shape *next_shape = receiver_shape->derive_transition(
                    thread, attr_name, ShapeTransitionVerb::Add);
                StorageLocation storage_location =
                    next_shape->resolve_present_property(attr_name);
                assert(storage_location.is_found());
                if(storage_location.kind == StorageKind::Inline)
                {
                    AttributeMutationPlan plan =
                        AttributeMutationPlan::add_own_property(
                            next_shape, storage_location);
                    ValidityCell *lookup_validity_cell =
                        receiver_object->get_shape()
                            ->get_class()
                            ->get_or_create_mro_shape_and_contents_validity_cell(
                                thread);
                    cache.populate(thread, code_object, receiver, plan,
                                   lookup_validity_cell);
                    store_attr_add_own_property_inline_fast(
                        thread, receiver, cache.plan, accumulator);
                    COMPLETE();
                }
            }
            if(likely(receiver_object->add_own_property(thread, attr_name,
                                                        accumulator)))
            {
                COMPLETE();
            }
        }
        MUSTTAIL return attribute_assignment_error(ARGS);
    }

    NOINLINE static INTERP_CC Value op_del_attr_cache_miss(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        uint8_t const_offset = pc[2];
        uint8_t cache_idx = pc[3];
        Value receiver = fp[reg];
        TValue<String> attr_name = TValue<String>::from_value_assumed(
            code_object->constant_table[const_offset].value());
        AttributeMutationInlineCache &cache =
            code_object->inline_caches.attribute_mutation_caches[cache_idx];
        AttributeDeleteDescriptor descriptor =
            resolve_attr_delete_descriptor(thread, receiver, attr_name);
        if(descriptor.is_found())
        {
            if(descriptor.is_cacheable())
            {
                cache.populate(thread, code_object, receiver, descriptor);
            }
            if(descriptor.plan.is_descriptor_delete())
            {
                INTERP_TRY(invoke_descriptor_mutation(
                    thread, fp, pc, code_object, accumulator, descriptor.plan,
                    receiver));
                COMPLETE();
            }
            delete_attr_from_plan(thread, receiver, descriptor.plan);
            COMPLETE();
        }
        MUSTTAIL return attribute_error(ARGS);
    }

    static INTERP_CC Value op_nop(PARAMS)
    {
        START(bytecode_length(Bytecode::Nop));
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_lda_constant(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LdaConstant).format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        accumulator = code_object->constant_table[index];
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_lda_smi(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LdaSmi).format_info(Width);
        START(layout.length());
        int32_t smi = read_operand<layout, 0>(pc);
        accumulator = Value::from_smi(smi);
        COMPLETE();
    }

    static INTERP_CC Value op_lda_true(PARAMS)
    {
        START(1);
        accumulator = Value::True();
        COMPLETE();
    }

    static INTERP_CC Value op_lda_false(PARAMS)
    {
        START(1);
        accumulator = Value::False();
        COMPLETE();
    }

    static INTERP_CC Value op_lda_none(PARAMS)
    {
        START(1);
        accumulator = Value::None();
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_ldar(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::Ldar).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        accumulator = fp[reg];
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_load_local_checked(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LoadLocalChecked).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        accumulator = fp[reg];
        if(unlikely(accumulator.is_not_present()))
        {
            MUSTTAIL return unbound_local_error(ARGS);
        }
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_make_cell(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::MakeCell).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        fp[reg] = thread->make_object_value<Cell>(fp[reg]).raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_load_cell_checked(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LoadCellChecked).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        accumulator = native_cast<Cell>(fp[reg])->value();
        if(unlikely(accumulator.is_not_present()))
        {
            MUSTTAIL return empty_cell_error(ARGS);
        }
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_store_cell(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::StoreCell).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        native_cast<Cell>(fp[reg])->set_value(thread, accumulator);
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_del_cell(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DelCell).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        Cell *cell = native_cast<Cell>(fp[reg]);
        if(unlikely(cell->value().is_not_present()))
        {
            MUSTTAIL return empty_cell_error(ARGS);
        }
        cell->set_value(thread, Value::not_present());
        COMPLETE();
    }

// Prevent replacement of the slot stores with a fill helper.
#pragma clang attribute push(__attribute__((no_builtin)), apply_to = function)
    static INTERP_CC Value op_enter(PARAMS)
    {
        START(3);
        int32_t n_slots = read_unaligned<uint16_t>(&pc[1]);
        assert((n_slots & 1) == 0);
        Value *slots = fp - n_slots;
        Value empty;
        empty.as.integer = value_not_present;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
        for(; n_slots > 0; n_slots -= 2)
        {
            slots[0] = empty;
            slots[1] = empty;
            slots += 2;
        }
        if(unlikely(thread->safepoint_requested()))
        {
            pc += instr_len;
            MUSTTAIL return op_committed_safepoint_with_accumulator_slow(ARGS);
        }
        COMPLETE();
    }
#pragma clang attribute pop

    static INTERP_CC Value op_copy_free_vars(PARAMS)
    {
        START(1);
        Function *function = native_cast<Function>(accumulator);
        assert(function->code_object.extract() == code_object);
        const Tuple *closure = function->closure().value().extract();
        int32_t count = int32_t(code_object->n_freevars);
        assert(count > 0);
        for(int32_t index = 0; index < count; ++index)
        {
            fp[-1 - index] = closure->item_unchecked(index);
        }
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_star(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::Star).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        fp[reg] = accumulator;
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_mov(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::Mov).format_info(Width);
        START(layout.length());
        RegisterIndex dst = read_operand<layout, 0>(pc);
        RegisterIndex src = read_operand<layout, 1>(pc);
        fp[dst] = fp[src];
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_mov_smi(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::MovSmi).format_info(Width);
        START(layout.length());
        RegisterIndex dst = read_operand<layout, 0>(pc);
        int32_t smi = read_operand<layout, 1>(pc);
        fp[dst] = Value::from_smi(smi);
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_del_local(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DelLocal).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        if(unlikely(fp[reg].is_not_present()))
        {
            MUSTTAIL return unbound_local_error(ARGS);
        }
        fp[reg] = Value::not_present();
        COMPLETE();
    }

#define LDAR_STAR_FASTPATH(idx)                                                \
    static INTERP_CC Value op_ldar##idx(PARAMS)                                \
    {                                                                          \
        START(1);                                                              \
        int32_t reg = -idx - 1;                                                \
        accumulator = fp[reg];                                                 \
        COMPLETE();                                                            \
    }                                                                          \
    static INTERP_CC Value op_star##idx(PARAMS)                                \
    {                                                                          \
        START(1);                                                              \
        int32_t reg = -idx - 1;                                                \
        fp[reg] = accumulator;                                                 \
        COMPLETE();                                                            \
    }

    LDAR_STAR_FASTPATH(0);
    LDAR_STAR_FASTPATH(1);
    LDAR_STAR_FASTPATH(2);
    LDAR_STAR_FASTPATH(3);
    LDAR_STAR_FASTPATH(4);
    LDAR_STAR_FASTPATH(5);
    LDAR_STAR_FASTPATH(6);
    LDAR_STAR_FASTPATH(7);
    LDAR_STAR_FASTPATH(8);
    LDAR_STAR_FASTPATH(9);
    LDAR_STAR_FASTPATH(10);
    LDAR_STAR_FASTPATH(11);
    LDAR_STAR_FASTPATH(12);
    LDAR_STAR_FASTPATH(13);
    LDAR_STAR_FASTPATH(14);
    LDAR_STAR_FASTPATH(15);
#undef LDAR_STAR_FASTPATH

    static ALWAYSINLINE Value
    load_module_global_slot_from_plan_inline(const ModuleGlobalSlotPlan &plan)
    {
        assert(plan.storage_owner != nullptr);
        return plan.storage_owner->read_storage_location(plan.storage_location);
    }

    static Value load_module_global_on_cache_miss(ThreadState *thread,
                                                  CodeObject *code_object,
                                                  uint32_t name_idx,
                                                  uint32_t cache_idx)
    {
        TValue<String> name = TValue<String>::from_value_assumed(
            code_object->constant_table[name_idx].value());
        ModuleObject *module = code_object->get_defining_module().extract();
        ModuleGlobalReadInlineCache &cache =
            code_object->inline_caches.module_global_read_caches[cache_idx];
        ModuleGlobalReadDescriptor descriptor =
            resolve_module_global_read_descriptor(thread, module, name);
        if(descriptor.is_cacheable())
        {
            cache.populate(thread, code_object, descriptor);
        }
        return load_module_global_from_plan(descriptor.plan);
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_lda_global_cache_miss(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LdaGlobal).format_info(Width);
        START(layout.length());
        uint32_t name_idx = read_operand<layout, 0>(pc);
        uint32_t cache_idx = read_operand<layout, 1>(pc);
        accumulator = load_module_global_on_cache_miss(thread, code_object,
                                                       name_idx, cache_idx);
        if(unlikely(accumulator.is_not_present()))
        {
            MUSTTAIL return module_global_name_error<layout>(ARGS);
        }
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_lda_global(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LdaGlobal).format_info(Width);
        START(layout.length());
        uint32_t cache_idx = read_operand<layout, 1>(pc);
        ModuleGlobalReadInlineCache &cache =
            code_object->inline_caches.module_global_read_caches[cache_idx];
        if(unlikely(!cache.matches()))
        {
            MUSTTAIL return op_lda_global_cache_miss<Width>(ARGS);
        }
        accumulator = load_module_global_slot_from_plan_inline(cache.slot);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_lda_global_to_cache_miss(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LdaGlobalTo).format_info(Width);
        START(layout.length());
        uint32_t name_idx = read_operand<layout, 0>(pc);
        uint32_t cache_idx = read_operand<layout, 1>(pc);
        Value result = load_module_global_on_cache_miss(thread, code_object,
                                                        name_idx, cache_idx);
        if(unlikely(result.is_not_present()))
        {
            accumulator = result;
            MUSTTAIL return module_global_name_error<layout>(ARGS);
        }
        RegisterIndex dest = read_operand<layout, 2>(pc);
        fp[dest] = result;
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_lda_global_to(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::LdaGlobalTo).format_info(Width);
        START(layout.length());
        uint32_t cache_idx = read_operand<layout, 1>(pc);
        ModuleGlobalReadInlineCache &cache =
            code_object->inline_caches.module_global_read_caches[cache_idx];
        if(unlikely(!cache.matches()))
        {
            MUSTTAIL return op_lda_global_to_cache_miss<Width>(ARGS);
        }
        RegisterIndex dest = read_operand<layout, 2>(pc);
        fp[dest] = load_module_global_slot_from_plan_inline(cache.slot);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_sta_global_cache_miss(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::StaGlobal).format_info(Width);
        START(layout.length());
        uint32_t name_idx = read_operand<layout, 0>(pc);
        uint32_t cache_idx = read_operand<layout, 1>(pc);
        TValue<String> name = TValue<String>::from_value_assumed(
            code_object->constant_table[name_idx].value());
        ModuleObject *module = code_object->get_defining_module().extract();
        ModuleGlobalMutationInlineCache &cache =
            code_object->inline_caches.module_global_mutation_caches[cache_idx];
        ModuleGlobalWriteDescriptor descriptor =
            resolve_module_global_write_descriptor(thread, module, name);
        if(unlikely(!descriptor.is_found()))
        {
            MUSTTAIL return module_global_assignment_error(ARGS);
        }
        if(descriptor.is_cacheable())
        {
            cache.populate(thread, code_object, descriptor);
        }
        bool stored = store_module_global_from_plan(
            thread, module, descriptor.plan, accumulator);
        if(unlikely(!stored))
        {
            MUSTTAIL return module_global_assignment_error(ARGS);
        }
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_sta_global(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::StaGlobal).format_info(Width);
        START(layout.length());
        uint32_t cache_idx = read_operand<layout, 1>(pc);
        ModuleGlobalMutationInlineCache &cache =
            code_object->inline_caches.module_global_mutation_caches[cache_idx];
        if(unlikely(!cache.matches()))
        {
            MUSTTAIL return op_sta_global_cache_miss<Width>(ARGS);
        }
        store_module_global_from_store_existing_plan(
            thread, cache.store_existing, accumulator);
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_del_global(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DelGlobal).format_info(Width);
        START(layout.length());
        uint32_t name_idx = read_operand<layout, 0>(pc);
        TValue<String> name = TValue<String>::from_value_assumed(
            code_object->constant_table[name_idx].value());
        ModuleObject *module = code_object->get_defining_module().extract();
        ModuleGlobalDeleteDescriptor descriptor =
            resolve_module_global_delete_descriptor(thread, module, name);
        if(unlikely(!descriptor.is_found()))
        {
            MUSTTAIL return module_global_name_error<layout>(ARGS);
        }
        bool deleted =
            delete_module_global_from_plan(thread, module, descriptor.plan);
        if(unlikely(!deleted))
        {
            MUSTTAIL return module_global_name_error<layout>(ARGS);
        }
        COMPLETE();
    }

    template <AttributeReadMode Mode>
    static ALWAYSINLINE INTERP_CC Value op_load_attribute(PARAMS)
    {
        START(attribute_read_length<Mode>);
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[reg];
        AttributeReadInlineCache &cache =
            code_object->inline_caches.attribute_read_caches[cache_idx];
        if(unlikely(!cache.matches(receiver)))
        {
            MUSTTAIL return op_load_attr_cache_miss<Mode>(ARGS);
        }
        if constexpr(Mode == AttributeReadMode::Method)
        {
            if(splits_method_binding(cache.plan))
            {
                Value selected =
                    read_plan_storage_owner(receiver, cache.plan)
                        ->read_storage_location(cache.plan.storage_location);
                write_split_method_pair(fp, pc, receiver, cache.plan, selected);
                COMPLETE();
            }
        }
        AttributeLoadPlanStatus plan_status =
            load_attr_from_plan_inline(receiver, cache.plan, accumulator);
        if(unlikely(plan_status ==
                    AttributeLoadPlanStatus::RequiresDescriptorDispatch))
        {
            MUSTTAIL return op_load_attr_descriptor_hit(ARGS);
        }
        if(unlikely(plan_status == AttributeLoadPlanStatus::Slow))
        {
            MUSTTAIL return op_load_attr_cache_miss<Mode>(ARGS);
        }
        if constexpr(Mode == AttributeReadMode::Method)
        {
            if(unlikely(accumulator.is_not_present()))
            {
                MUSTTAIL return attribute_error(ARGS);
            }
            write_method_pair(fp, method_pair_operand(pc), accumulator,
                              Value::not_present());
        }
        COMPLETE();
    }

    static INTERP_CC Value op_load_attr(PARAMS)
    {
        MUSTTAIL return op_load_attribute<AttributeReadMode::Value>(ARGS);
    }

    static INTERP_CC Value op_load_method(PARAMS)
    {
        MUSTTAIL return op_load_attribute<AttributeReadMode::Method>(ARGS);
    }

    static INTERP_CC Value op_finish_load_method(PARAMS)
    {
        START(2);
        write_method_pair(fp, int8_t(pc[1]), accumulator, Value::not_present());
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_store_attr_cached_slow(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[reg];
        AttributeMutationInlineCache &cache =
            code_object->inline_caches.attribute_mutation_caches[cache_idx];
        if(cache.plan.is_add_own_property())
        {
            store_attr_add_own_property_inline_fast(thread, receiver,
                                                    cache.plan, accumulator);
            COMPLETE();
        }
        if(cache.plan.kind == AttributeMutationPlanKind::StoreExisting)
        {
            bool stored = false;
            bool has_exception;
            {
                // Destroy the nontrivial Expected before either MUSTTAIL edge.
                Expected<bool> result = store_attr_from_plan(
                    thread, receiver, cache.plan, accumulator);
                has_exception = result.has_exception();
                if(!has_exception)
                {
                    stored = result.value();
                }
            }
            if(unlikely(has_exception))
            {
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            if(unlikely(!stored))
            {
                MUSTTAIL return attribute_assignment_error(ARGS);
            }
            COMPLETE();
        }
        if(cache.plan.is_descriptor_set())
        {
            INTERP_TRY(invoke_descriptor_mutation(thread, fp, pc, code_object,
                                                  accumulator, cache.plan,
                                                  receiver));
            COMPLETE();
        }
        MUSTTAIL return op_store_attr_cache_miss(ARGS);
    }

    static INTERP_CC Value op_store_attr(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[reg];
        AttributeMutationInlineCache &cache =
            code_object->inline_caches.attribute_mutation_caches[cache_idx];
        if(unlikely(!cache.matches(receiver)))
        {
            MUSTTAIL return op_store_attr_cache_miss(ARGS);
        }
        if(unlikely(!store_attr_from_plan_inline_fast(thread, receiver,
                                                      cache.plan, accumulator)))
        {
            MUSTTAIL return op_store_attr_cached_slow(ARGS);
        }
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_del_attr_cached_slow(PARAMS)
    {
        START(4);
        Value receiver = fp[int8_t(pc[1])];
        const AttributeMutationPlan &plan =
            code_object->inline_caches.attribute_mutation_caches[pc[3]].plan;
        if(plan.is_descriptor_delete())
        {
            INTERP_TRY(invoke_descriptor_mutation(thread, fp, pc, code_object,
                                                  accumulator, plan, receiver));
            COMPLETE();
        }
        MUSTTAIL return op_del_attr_cache_miss(ARGS);
    }

    static INTERP_CC Value op_del_attr(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[reg];
        AttributeMutationInlineCache &cache =
            code_object->inline_caches.attribute_mutation_caches[cache_idx];
        if(unlikely(!cache.matches(receiver)))
        {
            MUSTTAIL return op_del_attr_cache_miss(ARGS);
        }
        if(unlikely(!cache.plan.is_delete_own_property()))
        {
            MUSTTAIL return op_del_attr_cached_slow(ARGS);
        }
        delete_attr_delete_own_property_inline_fast(thread, receiver,
                                                    cache.plan);
        COMPLETE();
    }

    static INTERP_CC Value op_get_item(PARAMS)
    {
        int32_t receiver_reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value receiver = fp[receiver_reg];
        Value key = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_direct_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::GetItem, cache_idx, receiver, key,
                pc + 3);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    static INTERP_CC Value op_get_item_from(PARAMS)
    {
        Value receiver = fp[int8_t(pc[1])];
        Value key = fp[int8_t(pc[2])];
        uint8_t cache_idx = pc[3];
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_direct_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::GetItem, cache_idx, receiver, key,
                pc + bytecode_length(Bytecode::GetItemFrom));
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    static INTERP_CC Value op_set_item(PARAMS)
    {
        int32_t receiver_reg = int8_t(pc[1]);
        int32_t value_reg = int8_t(pc[2]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[receiver_reg];
        Value key = accumulator;
        Value value = fp[value_reg];
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_direct_ternary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::SetItem, cache_idx, receiver, key,
                value, pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    static INTERP_CC Value op_del_item(PARAMS)
    {
        int32_t receiver_reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value receiver = fp[receiver_reg];
        Value key = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_direct_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::DelItem, cache_idx, receiver, key,
                pc + 3);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_add_smi_dispatch(PARAMS)
    {
        uint8_t cache_idx = pc[2];
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                static_cast<OperatorDispatchTableId>(
                    uint32_t(OperatorDispatchTableId::Add) + (pc[0] & 1)),
                cache_idx, a, b, pc + 3, pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_add_dispatch(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value a = fp[reg];
        Value b = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                static_cast<OperatorDispatchTableId>(
                    uint32_t(OperatorDispatchTableId::Add) + (pc[0] & 1)),
                cache_idx, a, b, pc + 3, pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

#define DEFINE_BINARY_REG_OPERATOR_HANDLER(function_name, table_id)            \
    NOINLINE static INTERP_CC Value function_name(PARAMS)                      \
    {                                                                          \
        int32_t reg = int8_t(pc[1]);                                           \
        uint8_t cache_idx = pc[2];                                             \
        Value a = fp[reg];                                                     \
        Value b = accumulator;                                                 \
        DispatchTableEntry next_dispatch_fun =                                 \
            dispatch_cached_reflectable_binary_operator(                       \
                thread, fp, pc, dispatch, code_object, accumulator,            \
                static_cast<OperatorDispatchTableId>(                          \
                    uint32_t(OperatorDispatchTableId::table_id) +              \
                    (pc[0] & 1)),                                              \
                cache_idx, a, b, pc + 3, pc + 4);                              \
        MUSTTAIL return next_dispatch_fun(ARGS);                               \
    }

#define DEFINE_BINARY_SMI_OPERATOR_HANDLER(function_name, table_id)            \
    NOINLINE static INTERP_CC Value function_name(PARAMS)                      \
    {                                                                          \
        uint8_t cache_idx = pc[2];                                             \
        Value a = accumulator;                                                 \
        Value b = Value::from_smi(int8_t(pc[1]));                              \
        DispatchTableEntry next_dispatch_fun =                                 \
            dispatch_cached_reflectable_binary_operator(                       \
                thread, fp, pc, dispatch, code_object, accumulator,            \
                static_cast<OperatorDispatchTableId>(                          \
                    uint32_t(OperatorDispatchTableId::table_id) +              \
                    (pc[0] & 1)),                                              \
                cache_idx, a, b, pc + 3, pc + 4);                              \
        MUSTTAIL return next_dispatch_fun(ARGS);                               \
    }

#define DEFINE_BINARY_OPERATOR_HANDLER(reg_function, smi_function, table_id)   \
    DEFINE_BINARY_REG_OPERATOR_HANDLER(reg_function, table_id)                 \
    DEFINE_BINARY_SMI_OPERATOR_HANDLER(smi_function, table_id)

    DEFINE_BINARY_OPERATOR_HANDLER(op_sub_dispatch, op_sub_smi_dispatch, Sub)
    DEFINE_BINARY_OPERATOR_HANDLER(op_mul_dispatch, op_mul_smi_dispatch, Mul)
    DEFINE_BINARY_REG_OPERATOR_HANDLER(op_matmul, MatMul)
    DEFINE_BINARY_OPERATOR_HANDLER(op_binary_pow, op_binary_pow_smi, BinaryPow)
    DEFINE_BINARY_REG_OPERATOR_HANDLER(op_truediv_dispatch, TrueDiv)
    DEFINE_BINARY_OPERATOR_HANDLER(op_floordiv_dispatch,
                                   op_floordiv_smi_dispatch, FloorDiv)
    DEFINE_BINARY_OPERATOR_HANDLER(op_mod_dispatch, op_mod_smi_dispatch, Mod)
    DEFINE_BINARY_OPERATOR_HANDLER(op_lshift_dispatch, op_lshift_smi_dispatch,
                                   LShift)
    DEFINE_BINARY_OPERATOR_HANDLER(op_rshift_dispatch, op_rshift_smi_dispatch,
                                   RShift)
    DEFINE_BINARY_OPERATOR_HANDLER(op_and_dispatch, op_and_smi_dispatch, And)
    DEFINE_BINARY_OPERATOR_HANDLER(op_xor_dispatch, op_xor_smi_dispatch, Xor)
    DEFINE_BINARY_OPERATOR_HANDLER(op_or_dispatch, op_or_smi_dispatch, Or)

#undef DEFINE_BINARY_OPERATOR_HANDLER
#undef DEFINE_BINARY_SMI_OPERATOR_HANDLER
#undef DEFINE_BINARY_REG_OPERATOR_HANDLER

    NOINLINE static INTERP_CC Value op_ternary_pow(PARAMS)
    {
        int32_t operand0_reg = int8_t(pc[1]);
        int32_t operand1_reg = int8_t(pc[2]);
        uint8_t cache_idx = pc[3];
        Value operand0 = fp[operand0_reg];
        Value operand1 = fp[operand1_reg];
        Value operand2 = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_ternary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::TernaryPow, cache_idx, operand0,
                operand1, operand2, pc + 4, pc + 5);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_negate_dispatch(PARAMS)
    {
        uint8_t cache_idx = pc[1];
        Value a = accumulator;
        DispatchTableEntry next_dispatch_fun = dispatch_cached_unary_operator(
            thread, fp, pc, dispatch, code_object, accumulator,
            OperatorDispatchTableId::Neg, cache_idx, a, pc + 2);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_plus_dispatch(PARAMS)
    {
        uint8_t cache_idx = pc[1];
        Value a = accumulator;
        DispatchTableEntry next_dispatch_fun = dispatch_cached_unary_operator(
            thread, fp, pc, dispatch, code_object, accumulator,
            OperatorDispatchTableId::Pos, cache_idx, a, pc + 2);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_invert_dispatch(PARAMS)
    {
        uint8_t cache_idx = pc[1];
        Value a = accumulator;
        DispatchTableEntry next_dispatch_fun = dispatch_cached_unary_operator(
            thread, fp, pc, dispatch, code_object, accumulator,
            OperatorDispatchTableId::Invert, cache_idx, a, pc + 2);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    static INTERP_CC Value op_add_smi(PARAMS)
    {
        START(4);
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_add_smi_dispatch(ARGS);
        }
        if(unlikely(__builtin_add_overflow(a.as.integer, b.as.integer,
                                           &accumulator.as.integer)))
        {
            accumulator.as.integer = static_cast<int64_t>(
                static_cast<uint64_t>(accumulator.as.integer) -
                static_cast<uint64_t>(b.as.integer));
            MUSTTAIL return op_add_smi_dispatch(ARGS);
        }

        COMPLETE();
    }

    static INTERP_CC Value op_add(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(unlikely(A_OR_B_NOT_SMI()))
        {
            MUSTTAIL return op_add_dispatch(ARGS);
        }
        if(unlikely(__builtin_add_overflow(a.as.integer, b.as.integer,
                                           &accumulator.as.integer)))
        {
            accumulator.as.integer = static_cast<int64_t>(
                static_cast<uint64_t>(accumulator.as.integer) -
                static_cast<uint64_t>(a.as.integer));
            MUSTTAIL return op_add_dispatch(ARGS);
        }

        COMPLETE();
    }

    static INTERP_CC Value op_sub_smi(PARAMS)
    {
        START(4);
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_sub_smi_dispatch(ARGS);
        }
        if(unlikely(__builtin_sub_overflow(a.as.integer, b.as.integer,
                                           &accumulator.as.integer)))
        {
            accumulator.as.integer = static_cast<int64_t>(
                static_cast<uint64_t>(accumulator.as.integer) +
                static_cast<uint64_t>(b.as.integer));
            MUSTTAIL return op_sub_smi_dispatch(ARGS);
        }

        COMPLETE();
    }

    static INTERP_CC Value op_sub(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(unlikely(A_OR_B_NOT_SMI()))
        {
            MUSTTAIL return op_sub_dispatch(ARGS);
        }
        if(unlikely(__builtin_sub_overflow(a.as.integer, b.as.integer,
                                           &accumulator.as.integer)))
        {
            // Recover b as a - (a - b) modulo the machine word size.
            accumulator.as.integer = static_cast<int64_t>(
                static_cast<uint64_t>(a.as.integer) -
                static_cast<uint64_t>(accumulator.as.integer));
            MUSTTAIL return op_sub_dispatch(ARGS);
        }

        COMPLETE();
    }

    static INTERP_CC Value op_mul(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(unlikely(A_OR_B_NOT_SMI()))
        {
            MUSTTAIL return op_mul_dispatch(ARGS);
        }
        Value dest;
        if(unlikely(__builtin_smulll_overflow(a.as.integer, b.get_smi(),
                                              &dest.as.integer)))
        {
            MUSTTAIL return op_mul_dispatch(ARGS);
        }
        accumulator = dest;

        COMPLETE();
    }

    static INTERP_CC Value op_mul_smi(PARAMS)
    {
        START(4);
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_mul_smi_dispatch(ARGS);
        }
        Value dest;
        if(unlikely(__builtin_smulll_overflow(a.as.integer, b.get_smi(),
                                              &dest.as.integer)))
        {
            MUSTTAIL return op_mul_smi_dispatch(ARGS);
        }
        accumulator = dest;

        COMPLETE();
    }

    static INTERP_CC Value op_lshift(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(unlikely(A_OR_B_NOT_SMI()))
        {
            MUSTTAIL return op_lshift_dispatch(ARGS);
        }
        int64_t shift_count = b.get_smi();
        if(unlikely(shift_count < 0))
            MUSTTAIL return raise_value_error_negative_shift_count(ARGS);
        int64_t value = a.get_smi();
        int64_t sign_bits = count_redundant_sign_bits(value);
        if(unlikely(uint64_t(shift_count) >= 64 ||
                    (value != 0 &&
                     shift_count + int64_t(value_tag_bits) > sign_bits)))
        {
            MUSTTAIL return op_lshift_dispatch(ARGS);
        }
        accumulator.as.integer =
            static_cast<int64_t>(uint64_t(a.as.integer) << shift_count);

        COMPLETE();
    }

    static INTERP_CC Value op_lshift_smi(PARAMS)
    {
        START(4);
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_lshift_smi_dispatch(ARGS);
        }
        int64_t shift_count = b.get_smi();
        // Bytecode invariant: codegen only emits LShiftSmi for shifts 0..63.
        assert(shift_count >= 0 && shift_count < 64);
        int64_t value = a.get_smi();
        int64_t sign_bits = count_redundant_sign_bits(value);
        if(unlikely(value != 0 &&
                    shift_count + int64_t(value_tag_bits) > sign_bits))
        {
            MUSTTAIL return op_lshift_smi_dispatch(ARGS);
        }
        accumulator.as.integer =
            static_cast<int64_t>(uint64_t(a.as.integer) << shift_count);

        COMPLETE();
    }

    static INTERP_CC Value op_rshift(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(unlikely(A_OR_B_NOT_SMI()))
        {
            MUSTTAIL return op_rshift_dispatch(ARGS);
        }

        int64_t shift_count = b.get_smi();
        if(unlikely(shift_count < 0))
            MUSTTAIL return raise_value_error_negative_shift_count(ARGS);
        if(unlikely(shift_count >= 64))
        {
            accumulator = Value::from_smi(a.get_smi() < 0 ? -1 : 0);
            COMPLETE();
        }
        accumulator.as.integer = a.as.integer >> shift_count;
        accumulator.as.integer &= ~value_not_smi_mask;

        COMPLETE();
    }

    static INTERP_CC Value op_rshift_smi(PARAMS)
    {
        START(4);
        Value a = accumulator;
        Value b = Value::from_smi(int8_t(pc[1]));
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_rshift_smi_dispatch(ARGS);
        }
        int64_t shift_count = b.get_smi();
        if(unlikely(shift_count < 0))
            MUSTTAIL return raise_value_error_negative_shift_count(ARGS);
        if(unlikely(shift_count >= 64))
        {
            accumulator = Value::from_smi(a.get_smi() < 0 ? -1 : 0);
            COMPLETE();
        }
        accumulator.as.integer = a.as.integer >> shift_count;
        accumulator.as.integer &= ~value_not_smi_mask;

        COMPLETE();
    }

#define DEFINE_BITWISE_REG_OPERATOR(name, op)                                  \
    static INTERP_CC Value op_##name(PARAMS)                                   \
    {                                                                          \
        START(4);                                                              \
        int32_t reg = int8_t(pc[1]);                                           \
        Value a = fp[reg];                                                     \
        Value b = accumulator;                                                 \
        if(unlikely(A_OR_B_NOT_SMI()))                                         \
        {                                                                      \
            MUSTTAIL return op_##name##_dispatch(ARGS);                        \
        }                                                                      \
        accumulator.as.integer = a.as.integer op b.as.integer;                 \
        COMPLETE();                                                            \
    }

#define DEFINE_BITWISE_SMI_OPERATOR(name, op)                                  \
    static INTERP_CC Value op_##name##_smi(PARAMS)                             \
    {                                                                          \
        START(4);                                                              \
        Value a = accumulator;                                                 \
        Value b = Value::from_smi(int8_t(pc[1]));                              \
        if(unlikely(A_NOT_SMI()))                                              \
        {                                                                      \
            MUSTTAIL return op_##name##_smi_dispatch(ARGS);                    \
        }                                                                      \
        accumulator.as.integer = a.as.integer op b.as.integer;                 \
        COMPLETE();                                                            \
    }

#define DEFINE_BITWISE_OPERATOR(name, op)                                      \
    DEFINE_BITWISE_REG_OPERATOR(name, op)                                      \
    DEFINE_BITWISE_SMI_OPERATOR(name, op)

    DEFINE_BITWISE_OPERATOR(and, &)
    DEFINE_BITWISE_OPERATOR(xor, ^)
    DEFINE_BITWISE_OPERATOR(or, |)

#undef DEFINE_BITWISE_OPERATOR
#undef DEFINE_BITWISE_SMI_OPERATOR
#undef DEFINE_BITWISE_REG_OPERATOR

    template <OperandWidth Width> static INTERP_CC Value op_is(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::TestIs).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        Value a = fp[reg];
        Value b = accumulator;

        accumulator =
            (a.as.integer == b.as.integer) ? Value::True() : Value::False();
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_is_not(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::TestIsNot).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        Value a = fp[reg];
        Value b = accumulator;
        accumulator =
            (a.as.integer != b.as.integer) ? Value::True() : Value::False();
        COMPLETE();
    }

    static INTERP_CC Value op_contains(PARAMS)
    {
        static constexpr uint32_t instr_len = 3;
        int32_t needle_reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value container = accumulator;
        Value needle = fp[needle_reg];
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_membership_operator(
                thread, fp, pc, dispatch, code_object, accumulator, cache_idx,
                container, needle, pc + instr_len);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_lt_dispatch(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value a = fp[reg];
        Value b = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::CompareLt, cache_idx, a, b, pc + 3,
                pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_le_dispatch(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value a = fp[reg];
        Value b = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::CompareLe, cache_idx, a, b, pc + 3,
                pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_ge_dispatch(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value a = fp[reg];
        Value b = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::CompareGe, cache_idx, a, b, pc + 3,
                pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_gt_dispatch(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value a = fp[reg];
        Value b = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::CompareGt, cache_idx, a, b, pc + 3,
                pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_eq_dispatch(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value a = fp[reg];
        Value b = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::CompareEq, cache_idx, a, b, pc + 3,
                pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value op_ne_dispatch(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[2];
        Value a = fp[reg];
        Value b = accumulator;
        DispatchTableEntry next_dispatch_fun =
            dispatch_cached_reflectable_binary_operator(
                thread, fp, pc, dispatch, code_object, accumulator,
                OperatorDispatchTableId::CompareNe, cache_idx, a, b, pc + 3,
                pc + 4);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    static INTERP_CC Value op_lt(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(likely(both_smi_or_bool(a, b)))
        {
            accumulator = smi_or_bool_comparison_value(a) <
                                  smi_or_bool_comparison_value(b)
                              ? Value::True()
                              : Value::False();
            COMPLETE();
        }
        MUSTTAIL return op_lt_dispatch(ARGS);
    }

    static INTERP_CC Value op_le(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(likely(both_smi_or_bool(a, b)))
        {
            accumulator = smi_or_bool_comparison_value(a) <=
                                  smi_or_bool_comparison_value(b)
                              ? Value::True()
                              : Value::False();
            COMPLETE();
        }
        MUSTTAIL return op_le_dispatch(ARGS);
    }

    static INTERP_CC Value op_ge(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(likely(both_smi_or_bool(a, b)))
        {
            accumulator = smi_or_bool_comparison_value(a) >=
                                  smi_or_bool_comparison_value(b)
                              ? Value::True()
                              : Value::False();
            COMPLETE();
        }
        MUSTTAIL return op_ge_dispatch(ARGS);
    }

    static INTERP_CC Value op_gt(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(likely(both_smi_or_bool(a, b)))
        {
            accumulator = smi_or_bool_comparison_value(a) >
                                  smi_or_bool_comparison_value(b)
                              ? Value::True()
                              : Value::False();
            COMPLETE();
        }
        MUSTTAIL return op_gt_dispatch(ARGS);
    }

    static INTERP_CC Value op_eq(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(likely(!a.is_ptr() && !b.is_ptr()))
        {
            // See if we have a bit difference after clearing the bit that
            // promotes booleans to 0/1 integers.
            uint64_t difference =
                (a.as.integer ^ b.as.integer) & value_boolean_to_integer_mask;
            accumulator = (difference == 0) ? Value::True() : Value::False();
            COMPLETE();
        }
        MUSTTAIL return op_eq_dispatch(ARGS);
    }

    static INTERP_CC Value op_ne(PARAMS)
    {
        START(4);
        int32_t reg = int8_t(pc[1]);
        Value a = fp[reg];
        Value b = accumulator;
        if(likely(!a.is_ptr() && !b.is_ptr()))
        {
            // See if we have a bit difference after clearing the bit that
            // promotes booleans to 0/1 integers.
            uint64_t difference =
                (a.as.integer ^ b.as.integer) & value_boolean_to_integer_mask;
            accumulator = (difference != 0) ? Value::True() : Value::False();
            COMPLETE();
        }
        MUSTTAIL return op_ne_dispatch(ARGS);
    }

    NOINLINE static INTERP_CC Value op_check_operator_not_implemented(PARAMS)
    {
        if(!accumulator.is_not_implemented_singleton())
        {
            START(1);
            COMPLETE();
        }

        DispatchTableEntry next_dispatch_fun =
            dispatch_binary_operator_from_continuation(
                thread, fp, pc, dispatch, code_object, accumulator, pc, pc + 1);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    NOINLINE static INTERP_CC Value
    op_check_ternary_operator_not_implemented(PARAMS)
    {
        if(!accumulator.is_not_implemented_singleton())
        {
            START(1);
            COMPLETE();
        }

        DispatchTableEntry next_dispatch_fun =
            dispatch_ternary_operator_from_continuation(
                thread, fp, pc, dispatch, code_object, accumulator, pc, pc + 1);
        MUSTTAIL return next_dispatch_fun(ARGS);
    }

    static INTERP_CC Value op_negate(PARAMS)
    {
        START(2);
        Value a = accumulator;
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_negate_dispatch(ARGS);
        }

        if(unlikely(__builtin_sub_overflow(0, a.as.integer,
                                           &accumulator.as.integer)))
        {
            accumulator.as.integer = static_cast<int64_t>(
                uint64_t{0} - static_cast<uint64_t>(accumulator.as.integer));
            MUSTTAIL return op_negate_dispatch(ARGS);
        }

        COMPLETE();
    }

    static INTERP_CC Value op_plus(PARAMS)
    {
        START(2);
        Value a = accumulator;
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_plus_dispatch(ARGS);
        }

        COMPLETE();
    }

    static INTERP_CC Value op_invert(PARAMS)
    {
        START(2);
        Value a = accumulator;
        if(unlikely(A_NOT_SMI()))
        {
            MUSTTAIL return op_invert_dispatch(ARGS);
        }

        accumulator.as.integer =
            ~a.as.integer & ~static_cast<int64_t>(value_tag_mask);

        COMPLETE();
    }

    static INTERP_CC Value op_sqrt(PARAMS)
    {
        START_UNARY_ACC();

        double value;
        if(a.is_smi())
        {
            value = static_cast<double>(a.get_smi());
        }
        else if(has_native_layout<Float>(a))
        {
            value = a.get_ptr<Float>()->value();
        }
        else
        {
            MUSTTAIL return op_sqrt_type_error(ARGS);
        }

        if(unlikely(value < 0.0))
        {
            MUSTTAIL return op_sqrt_domain_error(ARGS);
        }

        accumulator =
            thread->make_object_value<Float>(std::sqrt(value)).raw_value();
        COMPLETE();
    }

    static INTERP_CC Value op_canonicalize_hash(PARAMS)
    {
        START(1);
        accumulator = INTERP_TRY(canonicalize_hash_result(thread, accumulator))
                          .raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_dict_promote_string_keyed_slow(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictPromoteStringKeyed).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        TrustedDictBytecodeAccess::promote_string_keyed(
            thread, fp[receiver_reg].get_ptr<Dict>());
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_promote_string_keyed(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictPromoteStringKeyed).format_info(Width);
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        Dict *dict = fp[receiver_reg].get_ptr<Dict>();
        if(unlikely(dict->get_shape() ==
                    thread->get_exact_dict_string_key_shape()))
        {
            MUSTTAIL return op_dict_promote_string_keyed_slow<Width>(ARGS);
        }

        START(layout.length());
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value
    op_dict_try_string_keyed_setdefault_string_shape(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictTryStringKeyedSetDefault)
                .format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex key_reg = read_operand<layout, 1>(pc);
        RegisterIndex default_reg = read_operand<layout, 2>(pc);
        RegisterIndex result_reg = read_operand<layout, 3>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        TrustedDictBytecodeAccess::StringKeyedSetDefaultResult result =
            TrustedDictBytecodeAccess::try_string_keyed_setdefault(
                thread, fp[receiver_reg].get_ptr<Dict>(), fp[key_reg],
                fp[default_reg]);
        fp[result_reg] = result.value;
        accumulator = result.handled ? Value::True() : Value::False();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_try_string_keyed_setdefault(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictTryStringKeyedSetDefault)
                .format_info(Width);
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        Dict *dict = fp[receiver_reg].get_ptr<Dict>();
        if(unlikely(dict->get_shape() ==
                    thread->get_exact_dict_string_key_shape()))
        {
            MUSTTAIL return op_dict_try_string_keyed_setdefault_string_shape<
                Width>(ARGS);
        }

        START(layout.length());
        RegisterIndex result_reg = read_operand<layout, 3>(pc);
        fp[result_reg] = Value::None();
        accumulator = Value::False();
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value
    op_dict_try_string_keyed_pop_string_shape(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictTryStringKeyedPop).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex key_reg = read_operand<layout, 1>(pc);
        RegisterIndex result_reg = read_operand<layout, 2>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        TrustedDictBytecodeAccess::StringKeyedPopResult result =
            TrustedDictBytecodeAccess::try_string_keyed_pop(
                thread, fp[receiver_reg].get_ptr<Dict>(), fp[key_reg]);
        fp[result_reg] = result.value;
        accumulator = Value::from_smi(result.status);
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_try_string_keyed_pop(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictTryStringKeyedPop).format_info(Width);
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        Dict *dict = fp[receiver_reg].get_ptr<Dict>();
        if(unlikely(dict->get_shape() ==
                    thread->get_exact_dict_string_key_shape()))
        {
            MUSTTAIL return op_dict_try_string_keyed_pop_string_shape<Width>(
                ARGS);
        }

        START(layout.length());
        RegisterIndex result_reg = read_operand<layout, 2>(pc);
        fp[result_reg] = Value::None();
        accumulator = Value::from_smi(TrustedDictBytecodeAccess::PopGeneral);
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_probe_start(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictProbeStart).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex generation_reg = read_operand<layout, 1>(pc);
        RegisterIndex hash_idx_reg = read_operand<layout, 2>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(accumulator.is_smi());

        TValue<SMI> generation = TValue<SMI>::from_smi(0);
        size_t hash_idx;
        TrustedDictBytecodeAccess::probe_start(
            fp[receiver_reg].get_ptr<Dict>(),
            TValue<SMI>::from_value_unchecked(accumulator), &generation,
            &hash_idx);
        assert(hash_idx <= static_cast<size_t>(value_smi_max));
        fp[generation_reg] = generation.raw_value();
        fp[hash_idx_reg] = Value::from_smi(static_cast<int64_t>(hash_idx));
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_probe_for_lookup(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictProbeForLookup).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex hash_idx_reg = read_operand<layout, 1>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(accumulator.is_smi());
        assert(fp[hash_idx_reg].is_smi());

        int64_t result = TrustedDictBytecodeAccess::probe_for_lookup(
            fp[receiver_reg].get_ptr<Dict>(),
            TValue<SMI>::from_value_unchecked(accumulator),
            static_cast<size_t>(fp[hash_idx_reg].get_smi()));
        accumulator = Value::from_smi(result);
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_probe_for_insert(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictProbeForInsert).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex hash_idx_reg = read_operand<layout, 1>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(accumulator.is_smi());
        assert(fp[hash_idx_reg].is_smi());

        int64_t result = TrustedDictBytecodeAccess::probe_for_insert(
            fp[receiver_reg].get_ptr<Dict>(),
            TValue<SMI>::from_value_unchecked(accumulator),
            static_cast<size_t>(fp[hash_idx_reg].get_smi()));
        accumulator = Value::from_smi(result);
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_probe_advance(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictProbeAdvance).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(accumulator.is_smi());

        size_t hash_idx = TrustedDictBytecodeAccess::probe_advance(
            fp[receiver_reg].get_ptr<Dict>(),
            static_cast<size_t>(accumulator.get_smi()));
        assert(hash_idx <= static_cast<size_t>(value_smi_max));
        accumulator = Value::from_smi(static_cast<int64_t>(hash_idx));
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_entry_key(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictEntryKey).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(accumulator.is_smi());
        accumulator = TrustedDictBytecodeAccess::entry_key(
            fp[receiver_reg].get_ptr<Dict>(),
            static_cast<int32_t>(accumulator.get_smi()));
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_entry_value(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictEntryValue).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(accumulator.is_smi());
        accumulator = TrustedDictBytecodeAccess::entry_value(
            fp[receiver_reg].get_ptr<Dict>(),
            static_cast<int32_t>(accumulator.get_smi()));
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_entry_still_matches(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictEntryStillMatches).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex generation_reg = read_operand<layout, 1>(pc);
        RegisterIndex hash_idx_reg = read_operand<layout, 2>(pc);
        RegisterIndex entry_idx_reg = read_operand<layout, 3>(pc);
        RegisterIndex candidate_key_reg = read_operand<layout, 4>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(fp[generation_reg].is_smi());
        assert(fp[hash_idx_reg].is_smi());
        assert(fp[entry_idx_reg].is_smi());

        bool matches = TrustedDictBytecodeAccess::entry_still_matches(
            fp[receiver_reg].get_ptr<Dict>(),
            TValue<SMI>::from_value_unchecked(fp[generation_reg]),
            static_cast<size_t>(fp[hash_idx_reg].get_smi()),
            static_cast<int32_t>(fp[entry_idx_reg].get_smi()),
            fp[candidate_key_reg]);
        accumulator = matches ? Value::True() : Value::False();
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_dict_resize_for_insert_slow(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictResizeForInsert).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        TrustedDictBytecodeAccess::resize_for_insert(
            thread, fp[receiver_reg].get_ptr<Dict>());
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_resize_for_insert(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictResizeForInsert).format_info(Width);
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        if(unlikely(TrustedDictBytecodeAccess::needs_resize_for_insert(
               fp[receiver_reg].get_ptr<Dict>())))
        {
            MUSTTAIL return op_dict_resize_for_insert_slow<Width>(ARGS);
        }

        START(layout.length());
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_insert_new(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictInsertNew).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex hash_idx_reg = read_operand<layout, 1>(pc);
        RegisterIndex first_tombstone_idx_reg = read_operand<layout, 2>(pc);
        RegisterIndex hash_reg = read_operand<layout, 3>(pc);
        RegisterIndex key_reg = read_operand<layout, 4>(pc);
        RegisterIndex value_reg = read_operand<layout, 5>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(fp[hash_idx_reg].is_smi());
        assert(fp[hash_idx_reg].get_smi() >= 0);
        assert(fp[first_tombstone_idx_reg].is_smi());
        assert(fp[hash_reg].is_smi());
        TrustedDictBytecodeAccess::insert_new(
            thread, fp[receiver_reg].get_ptr<Dict>(),
            static_cast<size_t>(fp[hash_idx_reg].get_smi()),
            fp[first_tombstone_idx_reg].get_smi(),
            TValue<SMI>::from_value_unchecked(fp[hash_reg]), fp[key_reg],
            fp[value_reg]);
        accumulator = Value::None();
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_dict_overwrite_entry_slow(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictOverwriteEntry).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex entry_idx_reg = read_operand<layout, 1>(pc);
        RegisterIndex value_reg = read_operand<layout, 2>(pc);
        TrustedDictBytecodeAccess::overwrite_entry_slow(
            thread, fp[receiver_reg].get_ptr<Dict>(),
            static_cast<int32_t>(fp[entry_idx_reg].get_smi()), fp[value_reg]);
        accumulator = Value::None();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_overwrite_entry(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictOverwriteEntry).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex entry_idx_reg = read_operand<layout, 1>(pc);
        RegisterIndex value_reg = read_operand<layout, 2>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(fp[entry_idx_reg].is_smi());
        assert(fp[entry_idx_reg].get_smi() >= 0);
        if(unlikely(!TrustedDictBytecodeAccess::try_overwrite_entry(
               fp[receiver_reg].get_ptr<Dict>(),
               static_cast<int32_t>(fp[entry_idx_reg].get_smi()),
               fp[value_reg])))
            MUSTTAIL return op_dict_overwrite_entry_slow<Width>(ARGS);
        accumulator = Value::None();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_dict_delete_entry(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictDeleteEntry).format_info(Width);
        START(layout.length());
        RegisterIndex receiver_reg = read_operand<layout, 0>(pc);
        RegisterIndex hash_idx_reg = read_operand<layout, 1>(pc);
        assert(has_native_layout<Dict>(fp[receiver_reg]));
        assert(fp[hash_idx_reg].is_smi());
        assert(fp[hash_idx_reg].get_smi() >= 0);
        TrustedDictBytecodeAccess::delete_entry(
            thread, fp[receiver_reg].get_ptr<Dict>(),
            static_cast<size_t>(fp[hash_idx_reg].get_smi()));
        accumulator = Value::None();
        COMPLETE();
    }

    [[nodiscard]] static NOINLINE Value validate_truthiness_result(
        ThreadState *thread, Value result, TruthResultKind kind)
    {
        if(kind == TruthResultKind::Bool)
        {
            if(result == Value::True() || result == Value::False())
                return result;
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"__bool__ should return bool");
        }
        auto length = validate_length_result(thread, result);
        if(length.has_exception())
            return Value::exception_marker();
        return length.value() != 0 ? Value::True() : Value::False();
    }

    static NOINLINE DispatchTableEntry enter_truthiness_function(
        Value &accumulator, ThreadState *thread, Value *&fp, const uint8_t *&pc,
        void *&dispatch, CodeObject *&code_object,
        const OperatorInlineCache &entry, Value saved_receiver)
    {
        Value *slots = continuation_slots(fp, code_object);
        slots[0] = Value::from_smi(int64_t(entry.truth_result_kind));
        slots[-1] = saved_receiver;
        Value self = entry.has_self ? accumulator : Value::not_present();
        DispatchTableEntry target = enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object,
            TValue<Function>::from_oop(entry.function),
            OperatorCallArguments<0>{self}, 2, entry.adaptation);
        return target != nullptr ? target : dispatch_entry_for_pc(dispatch, pc);
    }

    enum class TruthinessCompletion
    {
        Bool,
        NotBool,
        JumpTrue,
        JumpFalse
    };

    template <TruthinessCompletion Completion, bool FromContinuation>
    static ALWAYSINLINE void
    complete_truthiness_result(Value &accumulator, Value result, Value receiver,
                               const uint8_t *&pc)
    {
        if constexpr(Completion == TruthinessCompletion::JumpTrue ||
                     Completion == TruthinessCompletion::JumpFalse)
        {
            bool take = (result == Value::True()) ==
                        (Completion == TruthinessCompletion::JumpTrue);
            const uint8_t *offset = pc + (FromContinuation ? 1 : 3);
            pc += FromContinuation ? 3 : 5;
            if(take)
                pc += read_unaligned<int16_t>(offset);
            accumulator = receiver;
        }
        else
        {
            if constexpr(Completion == TruthinessCompletion::NotBool)
                result.as.integer ^= int64_t{1} << value_tag_bits;
            accumulator = result;
            pc += FromContinuation ? 1 : 3;
        }
    }

    enum class TruthinessLookup
    {
        Cache,
        Walk,
    };

    template <TruthinessCompletion Completion,
              TruthinessLookup Lookup = TruthinessLookup::Cache>
    NOINLINE static INTERP_CC Value op_truthiness_dispatch(PARAMS)
    {
        Value receiver = accumulator;
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[pc[1]];
        OperatorInlineCache entry;
        if constexpr(Lookup == TruthinessLookup::Cache)
        {
            if(unlikely(!cache.matches_unary(receiver)))
            {
                MUSTTAIL return op_truthiness_dispatch<Completion,
                                                       TruthinessLookup::Walk>(
                    ARGS);
            }
            entry = cache;
        }
        else
        {
            auto selected =
                walk_operator_table<NotImplementedPolicy::ReturnValue>(
                    thread, OperatorDispatchTableId::Truthiness, 0,
                    OperatorCacheability::CacheableDirectOnly, receiver,
                    Value::not_present(), Value::not_present(),
                    {fp, pc, code_object, accumulator});
            if(selected.status == OperatorWalkStatus::PropagatePendingException)
            {
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            receiver = accumulator;
            if(selected.status == OperatorWalkStatus::NativeResult)
            {
                Value result = validate_truthiness_result(
                    thread, selected.result,
                    selected.cache_entry.truth_result_kind);
                if(unlikely(result.is_exception_marker()))
                {
                    MUSTTAIL return propagate_pending_exception(ARGS);
                }
                complete_truthiness_result<Completion, false>(
                    accumulator, result, receiver, pc);
                START(0);
                COMPLETE();
            }
            assert(selected.status == OperatorWalkStatus::CallTrustedHandler ||
                   selected.status ==
                       OperatorWalkStatus::CallUntrustedFunction);
            install_operator_cache_if_cacheable(thread, code_object, &cache,
                                                selected);
            entry = selected.cache_entry;
        }
        constexpr bool preserve_receiver =
            Completion == TruthinessCompletion::JumpTrue ||
            Completion == TruthinessCompletion::JumpFalse;
        if(!entry.trusted_handler.is_null())
        {
            // A short-circuit jump needs the original operand even if the
            // handler moves it. Use the same scanned slot as managed calls.
            if constexpr(preserve_receiver)
                continuation_slots(fp, code_object)[-1] = receiver;
            publish_native_frame(thread, fp, code_object);
            Value result = entry.trusted_handler.unary(thread, receiver);
            if(!result.is_exception_marker())
                result = validate_truthiness_result(thread, result,
                                                    entry.truth_result_kind);
            if constexpr(preserve_receiver)
            {
                Value &saved = continuation_slots(fp, code_object)[-1];
                receiver = saved;
                saved = Value::not_present();
            }
            if(unlikely(result.is_exception_marker()))
            {
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            complete_truthiness_result<Completion, false>(accumulator, result,
                                                          receiver, pc);
            START(0);
            COMPLETE();
        }
        DispatchTableEntry target = enter_truthiness_function(
            accumulator, thread, fp, pc, dispatch, code_object, entry,
            preserve_receiver ? receiver : Value::not_present());
        MUSTTAIL return target(ARGS);
    }

    template <TruthinessCompletion Completion>
    NOINLINE static INTERP_CC Value op_finish_truthiness(PARAMS)
    {
        Value *slots = continuation_slots(fp, code_object);
        Value saved_kind = slots[0];
        assert(saved_kind.is_smi());
        assert(saved_kind.get_smi() == int64_t(TruthResultKind::Bool) ||
               saved_kind.get_smi() == int64_t(TruthResultKind::Length));
        accumulator = validate_truthiness_result(
            thread, accumulator, TruthResultKind(saved_kind.get_smi()));
        if(unlikely(accumulator.is_exception_marker()))
        {
            // Attribute validation errors to the bundled conversion site.
            pc -= 2;
            MUSTTAIL return propagate_pending_exception(ARGS);
        }
        Value receiver = Value::not_present();
        if constexpr(Completion == TruthinessCompletion::JumpTrue ||
                     Completion == TruthinessCompletion::JumpFalse)
            receiver = slots[-1];
        complete_truthiness_result<Completion, true>(accumulator, accumulator,
                                                     receiver, pc);
        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_to_bool(PARAMS)
    {
        START(3);
        Value a = accumulator;
        if(unlikely((a.as.integer & value_ptr_mask) != 0))
        {
            MUSTTAIL return op_truthiness_dispatch<TruthinessCompletion::Bool>(
                ARGS);
        }

        accumulator = a.is_truthy() ? Value::True() : Value::False();
        COMPLETE();
    }

    static INTERP_CC Value op_to_bool_not(PARAMS)
    {
        START(3);
        Value a = accumulator;
        if(unlikely((a.as.integer & value_ptr_mask) != 0))
        {
            MUSTTAIL return op_truthiness_dispatch<
                TruthinessCompletion::NotBool>(ARGS);
        }

        accumulator = a.is_truthy() ? Value::False() : Value::True();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_function(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateFunction).format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        TValue<CodeObject> code_obj = TValue<CodeObject>::from_value_assumed(
            code_object->constant_table[index].value());

        accumulator = thread
                          ->make_object_value<Function>(
                              code_obj, code_obj.extract()->docstring.value())
                          .raw_value();

        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_function_with_defaults(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateFunctionWithDefaults)
                .format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        RegisterIndex defaults_reg = read_operand<layout, 1>(pc);
        TValue<CodeObject> code_obj = TValue<CodeObject>::from_value_assumed(
            code_object->constant_table[index].value());
        TValue<Tuple> defaults =
            TValue<Tuple>::from_value_assumed(fp[defaults_reg]);

        accumulator = thread
                          ->make_object_value<Function>(
                              code_obj, code_obj.extract()->docstring.value(),
                              Optional<TValue<Tuple>>::some(defaults))
                          .raw_value();

        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_function_with_closure(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateFunctionWithClosure)
                .format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        RegisterIndex closure_reg = read_operand<layout, 1>(pc);
        TValue<CodeObject> code = TValue<CodeObject>::from_value_assumed(
            code_object->constant_table[index].value());
        TValue<Tuple> closure =
            TValue<Tuple>::from_value_assumed(fp[closure_reg]);
        accumulator = thread
                          ->make_object_value<Function>(
                              code, code.extract()->docstring.value(),
                              Optional<TValue<Tuple>>::none(),
                              Optional<TValue<Tuple>>::some(closure))
                          .raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_function_with_defaults_and_closure(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateFunctionWithDefaultsAndClosure)
                .format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        RegisterIndex defaults_reg = read_operand<layout, 1>(pc);
        RegisterIndex closure_reg = read_operand<layout, 2>(pc);
        TValue<CodeObject> code = TValue<CodeObject>::from_value_assumed(
            code_object->constant_table[index].value());
        TValue<Tuple> defaults =
            TValue<Tuple>::from_value_assumed(fp[defaults_reg]);
        TValue<Tuple> closure =
            TValue<Tuple>::from_value_assumed(fp[closure_reg]);
        accumulator = thread
                          ->make_object_value<Function>(
                              code, code.extract()->docstring.value(),
                              Optional<TValue<Tuple>>::some(defaults),
                              Optional<TValue<Tuple>>::some(closure))
                          .raw_value();
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value incompatible_instance_storage(PARAMS)
    {
        ExceptionalTarget target = set_builtin_exception_and_resolve_frame_exit(
            thread, fp, pc, code_object, L"TypeError",
            L"native instance layout requires a builtin allocator");
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_instance_known_class(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateInstanceKnownClass)
                .format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        ClassObject *cls = native_cast<ClassObject>(
            code_object->constant_table[index].value());
        if(unlikely(cls->instance_native_layout_id() !=
                    NativeLayoutId::Instance))
        {
            MUSTTAIL return incompatible_instance_storage(ARGS);
        }
        accumulator = Value::from_oop(thread->make_internal_raw<Instance>(cls));

        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value create_list_known_class_slow(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateListKnownClass).format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        TValue<ClassObject> cls = TValue<ClassObject>::from_value_assumed(
            code_object->constant_table[index].value());
        accumulator = allocate_default_list(thread, cls).raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_list_known_class(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateListKnownClass).format_info(Width);
        uint32_t index = read_operand<layout, 0>(pc);
        TValue<ClassObject> cls = TValue<ClassObject>::from_value_assumed(
            code_object->constant_table[index].value());
        if(unlikely(cls.extract()->instance_native_layout_id() !=
                    NativeLayoutId::List))
        {
            MUSTTAIL return incompatible_instance_storage(ARGS);
        }
        MUSTTAIL return create_list_known_class_slow<Width>(ARGS);
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_exception_known_class(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateExceptionKnownClass)
                .format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        TValue<ClassObject> cls = TValue<ClassObject>::from_value_assumed(
            code_object->constant_table[index].value());
        if(unlikely(cls.extract()->instance_native_layout_id() !=
                    NativeLayoutId::Exception))
        {
            MUSTTAIL return incompatible_instance_storage(ARGS);
        }
        accumulator = allocate_default_exception(thread, cls).raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_stop_iteration_known_class(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateStopIterationKnownClass)
                .format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        TValue<ClassObject> cls = TValue<ClassObject>::from_value_assumed(
            code_object->constant_table[index].value());
        if(unlikely(cls.extract()->instance_native_layout_id() !=
                    NativeLayoutId::StopIteration))
        {
            MUSTTAIL return incompatible_instance_storage(ARGS);
        }
        accumulator = allocate_default_stop_iteration(thread, cls).raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value create_os_error_slow(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateOSError).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        TValue<ClassObject> cls =
            TValue<ClassObject>::from_value_assumed(fp[reg]);
        accumulator = allocate_default_os_error(thread, cls).raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_os_error(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateOSError).format_info(Width);
        RegisterIndex reg = read_operand<layout, 0>(pc);
        Value cls_value = fp[reg];
        if(unlikely(
               !has_native_layout<ClassObject>(cls_value) ||
               cls_value.get_ptr<ClassObject>()->instance_native_layout_id() !=
                   NativeLayoutId::OSError))
        {
            MUSTTAIL return incompatible_instance_storage(ARGS);
        }
        MUSTTAIL return create_os_error_slow<Width>(ARGS);
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_is_instance_of_known_class(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::IsInstanceOfKnownClass).format_info(Width);
        START(layout.length());
        uint32_t index = read_operand<layout, 0>(pc);
        ClassObject *target_class = native_cast<ClassObject>(
            code_object->constant_table[index].value());
        ClassObject *actual_class = thread->class_of_value(accumulator);
        accumulator = actual_class == target_class ||
                              is_subclass_of(actual_class, target_class)
                          ? Value::True()
                          : Value::False();

        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_create_list(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateList).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        uint32_t n_items = read_operand<layout, 1>(pc);

        TValue<List> list = thread->make_object_value<List>(thread, n_items);
        for(uint32_t idx = 0; idx < n_items; ++idx)
        {
            list.extract()->set_item_unchecked(thread, idx,
                                               fp[reg - int32_t(idx)]);
        }
        accumulator = list.raw_value();

        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_list_append(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ListAppend).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<List>(fp[reg]));
        List *builder = fp[reg].get_ptr<List>();
        assert(builder->get_shape() ==
               thread->get_machine()->list_class()->get_instance_root_shape());
        builder->append(thread, accumulator);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value
    op_dict_try_string_keyed_insert_if_absent(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictTryStringKeyedInsertIfAbsent)
                .format_info(Width);
        START(layout.length());
        RegisterIndex dict_reg = read_operand<layout, 0>(pc);
        RegisterIndex key_reg = read_operand<layout, 1>(pc);
        RegisterIndex value_reg = read_operand<layout, 2>(pc);
        RegisterIndex result_reg = read_operand<layout, 3>(pc);
        assert(has_native_layout<Dict>(fp[dict_reg]));
        Dict *dict = fp[dict_reg].get_ptr<Dict>();
        fp[result_reg] = Value::None();
        accumulator = Value::False();
        if(dict->get_shape() == thread->get_exact_dict_string_key_shape())
        {
            if(is_exact_string(thread, fp[key_reg]))
            {
                bool inserted = dict->string_keyed_insert_if_absent(
                    thread, TValue<String>::from_value_unchecked(fp[key_reg]),
                    fp[value_reg]);
                fp[result_reg] = inserted ? Value::True() : Value::False();
                accumulator = Value::True();
            }
            else
            {
                TrustedDictBytecodeAccess::promote_string_keyed(thread, dict);
            }
        }
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_dict_next_entry(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::DictNextEntry).format_info(Width);
        START(layout.length());
        RegisterIndex source_reg = read_operand<layout, 0>(pc);
        RegisterIndex index_reg = read_operand<layout, 1>(pc);
        RegisterIndex entry_reg = read_operand<layout, 2>(pc);
        assert(has_native_layout<Dict>(fp[source_reg]));
        assert(fp[index_reg].is_smi() && fp[index_reg].get_smi() >= 0);
        size_t index = static_cast<size_t>(fp[index_reg].get_smi());
        Value key = Value::None(), value = Value::None();
        TValue<SMI> hash = TValue<SMI>::from_smi(0);
        bool found = TrustedDictBytecodeAccess::next_entry(
            fp[source_reg].get_ptr<Dict>(), index, key, value, hash);
        fp[index_reg] = Value::from_smi(static_cast<int64_t>(index));
        fp[entry_reg] = key;
        fp[entry_reg - 1] = value;
        fp[entry_reg - 2] = hash.raw_value();
        accumulator = found ? Value::True() : Value::False();
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_build_call_keywords(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::BuildCallKeywords).format_info(Width);
        Shape *shape = accumulator.is_ptr()
                           ? accumulator.get_ptr<Object>()->get_shape()
                           : nullptr;
        RegisterIndex callable_reg = read_operand<layout, 0>(pc);
        RegisterIndex dict_reg = read_operand<layout, 1>(pc);
        const bool exact_general =
            shape == thread->get_exact_dict_general_shape();
        bool copy_source = shape == thread->get_exact_dict_string_key_shape();
        if(exact_general)
        {
            // Rebuild valid transports in string-keyed storage. A general
            // source with non-string keys can still be copied if no string
            // subclass key needs normalization.
            for(Dict::EntryView entry: *accumulator.get_ptr<Dict>())
            {
                if(!has_native_layout<String>(entry.key))
                {
                    copy_source = true;
                }
                else if(!is_exact_string(thread, entry.key))
                {
                    copy_source = false;
                    break;
                }
            }
        }
        if(copy_source)
        {
            fp[dict_reg] =
                accumulator.get_ptr<Dict>()->copy(thread).raw_value();
            accumulator = Value::None();
            START(layout.length());
            COMPLETE();
        }
        // Install the fresh destination before callbacks; normal helper returns
        // produce None in the accumulator without a result-store continuation.
        fp[dict_reg] = thread->make_object_value<Dict>(thread).raw_value();
        Value args[] = {accumulator, fp[dict_reg], fp[callable_reg]};
        TValue<Function> function =
            exact_general
                ? thread->get_machine()->call_keyword_merge_function()
                : thread->get_machine()->call_keyword_mapping_function();
        DispatchTableEntry target = enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object, function,
            {args + 2, 3}, layout.length(), FunctionCallAdaptation::FixedArity);
        if(target != nullptr)
        {
            MUSTTAIL return target(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_merge_call_keywords(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::MergeCallKeywords).format_info(Width);
        RegisterIndex callable_reg = read_operand<layout, 0>(pc);
        RegisterIndex dict_reg = read_operand<layout, 1>(pc);
        assert(has_native_layout<Dict>(fp[dict_reg]));
        Shape *source_shape = accumulator.is_ptr()
                                  ? accumulator.get_ptr<Object>()->get_shape()
                                  : nullptr;
        Dict *destination = fp[dict_reg].get_ptr<Dict>();
        if(source_shape == thread->get_exact_dict_string_key_shape() &&
           destination->get_shape() ==
               thread->get_exact_dict_string_key_shape())
        {
            Optional<TValue<String>> duplicate =
                destination->merge_string_keyed_unique(
                    thread, accumulator.get_ptr<Dict>());
            if(duplicate.has_value())
            {
                accumulator = raise_duplicate_call_keyword(
                    thread, fp[callable_reg], duplicate.value());
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            accumulator = Value::None();
            START(layout.length());
            COMPLETE();
        }
        Value args[] = {accumulator, fp[dict_reg], fp[callable_reg]};
        TValue<Function> function =
            source_shape == thread->get_exact_dict_string_key_shape() ||
                    source_shape == thread->get_exact_dict_general_shape()
                ? thread->get_machine()->call_keyword_merge_function()
                : thread->get_machine()->call_keyword_mapping_function();
        DispatchTableEntry target = enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object, function,
            {args + 2, 3}, layout.length(), FunctionCallAdaptation::FixedArity);
        if(target != nullptr)
        {
            MUSTTAIL return target(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_add_call_keyword(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::AddCallKeyword).format_info(Width);
        RegisterIndex callable_reg = read_operand<layout, 0>(pc);
        RegisterIndex dict_reg = read_operand<layout, 1>(pc);
        uint32_t key_index = read_operand<layout, 2>(pc);
        RegisterIndex value_reg = read_operand<layout, 3>(pc);
        TValue<String> key = TValue<String>::from_value_assumed(
            code_object->constant_table[key_index].value());
        assert(is_exact_string(thread, key.raw_value()));
        assert(has_native_layout<Dict>(fp[dict_reg]));
        Dict *destination = fp[dict_reg].get_ptr<Dict>();
        if(destination->get_shape() ==
           thread->get_exact_dict_string_key_shape())
        {
            if(!destination->string_keyed_insert_if_absent(thread, key,
                                                           fp[value_reg]))
            {
                accumulator =
                    raise_duplicate_call_keyword(thread, fp[callable_reg], key);
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            accumulator = Value::None();
            START(layout.length());
            COMPLETE();
        }
        Value args[] = {fp[value_reg], key.raw_value(), fp[dict_reg],
                        fp[callable_reg]};
        TValue<Function> function =
            thread->get_machine()->call_keyword_add_function();
        DispatchTableEntry target = enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object, function,
            {args + 3, 4}, layout.length(), FunctionCallAdaptation::FixedArity);
        if(target != nullptr)
        {
            MUSTTAIL return target(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_list_extend(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ListExtend).format_info(Width);
        RegisterIndex builder_reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<List>(fp[builder_reg]));
        List *builder = fp[builder_reg].get_ptr<List>();
        assert(builder->get_shape() == thread->get_exact_list_shape());
        Value source = accumulator;
        Shape *source_shape =
            source.is_ptr() ? source.get_ptr<Object>()->get_shape() : nullptr;
        if(source_shape == thread->get_exact_tuple_shape())
        {
            builder->extend_from_tuple(thread, source.get_ptr<Tuple>());
            accumulator = Value::None();
            START(layout.length());
            COMPLETE();
        }
        if(source_shape == thread->get_exact_list_shape())
        {
            builder->extend_from_list(thread, source.get_ptr<List>());
            accumulator = Value::None();
            START(layout.length());
            COMPLETE();
        }

        Value args[] = {source, fp[builder_reg]};
        TValue<Function> function =
            thread->get_machine()->list_extend_function();
        DispatchTableEntry target = enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object, function,
            {args + 1, 2}, layout.length(), FunctionCallAdaptation::FixedArity);
        if(target != nullptr)
        {
            MUSTTAIL return target(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_list_to_tuple(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ListToTuple).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        assert(has_native_layout<List>(fp[reg]));
        List *builder = fp[reg].get_ptr<List>();
        assert(builder->get_shape() ==
               thread->get_machine()->list_class()->get_instance_root_shape());
        fp[reg] = builder->to_tuple(thread).raw_value();
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_to_exact_tuple_slow(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ToExactTuple).format_info(Width);
        RegisterIndex source_reg = read_operand<layout, 0>(pc);

        TValue<Function> function =
            thread->get_machine()->iterable_to_exact_tuple_function();
        DispatchTableEntry target = enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object, function,
            {fp + source_reg, 1}, layout.length(),
            FunctionCallAdaptation::FixedArity);
        if(target != nullptr)
        {
            MUSTTAIL return target(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    NOINLINE static INTERP_CC Value op_to_exact_list_slow(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ToExactList).format_info(Width);
        RegisterIndex source_reg = read_operand<layout, 0>(pc);

        TValue<Function> function =
            thread->get_machine()->iterable_to_exact_list_function();
        DispatchTableEntry target = enter_function_frame_from_positional_args(
            accumulator, thread, fp, pc, dispatch, code_object, function,
            {fp + source_reg, 1}, layout.length(),
            FunctionCallAdaptation::FixedArity);
        if(target != nullptr)
        {
            MUSTTAIL return target(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_to_exact_tuple(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ToExactTuple).format_info(Width);
        RegisterIndex source_reg = read_operand<layout, 0>(pc);
        Value source = fp[source_reg];
        if(likely(source.is_ptr() && source.get_ptr<Object>()->get_shape() ==
                                         thread->get_exact_tuple_shape()))
        {
            accumulator = source;
            START(layout.length());
            COMPLETE();
        }
        MUSTTAIL return op_to_exact_tuple_slow<Width>(ARGS);
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_to_exact_list(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ToExactList).format_info(Width);
        RegisterIndex source_reg = read_operand<layout, 0>(pc);
        Value source = fp[source_reg];
        if(likely(source.is_ptr() && source.get_ptr<Object>()->get_shape() ==
                                         thread->get_exact_list_shape()))
        {
            accumulator = source;
            START(layout.length());
            COMPLETE();
        }
        MUSTTAIL return op_to_exact_list_slow<Width>(ARGS);
    }

    template <OperandWidth Width> static INTERP_CC Value op_create_tuple(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateTuple).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        uint32_t n_items = read_operand<layout, 1>(pc);

        accumulator =
            Tuple::from_frame_arguments(thread, fp, reg, n_items).raw_value();

        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_binary_slice(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateBinarySlice).format_info(Width);
        START(layout.length());
        RegisterIndex start_reg = read_operand<layout, 0>(pc);

        accumulator =
            make_slice(thread, fp[start_reg], accumulator, Value::None())
                .raw_value();

        COMPLETE();
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_create_ternary_slice(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateTernarySlice).format_info(Width);
        START(layout.length());
        RegisterIndex start_reg = read_operand<layout, 0>(pc);
        RegisterIndex stop_reg = read_operand<layout, 1>(pc);

        accumulator =
            make_slice(thread, fp[start_reg], fp[stop_reg], accumulator)
                .raw_value();

        COMPLETE();
    }

    [[nodiscard]] NOINLINE static Expected<TValue<Dict>>
    create_dict_literal(ThreadState *thread, Value *fp, RegisterIndex reg,
                        uint32_t n_items)
    {
        // Insertion may execute __hash__ or __eq__ and run reclamation. The
        // inputs are in the published caller frame, but the partial dictionary
        // is not in that frame or the accumulator yet.
        StackRoot<TValue<Dict>> dict(thread,
                                     thread->make_object_value<Dict>(thread));
        for(uint32_t idx = 0; idx < n_items; ++idx)
        {
            Value key = fp[reg - int32_t(idx) * 2];
            Value value = fp[reg - int32_t(idx) * 2 - 1];
            CL_TRY(dict.extract()->set_item(thread, key, value));
        }
        return Expected<TValue<Dict>>::ok(dict.value());
    }

    template <OperandWidth Width> static INTERP_CC Value op_create_dict(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateDict).format_info(Width);
        START(layout.length());
        RegisterIndex reg = read_operand<layout, 0>(pc);
        uint32_t n_items = read_operand<layout, 1>(pc);
        publish_native_frame(thread, fp, code_object);
        Expected<TValue<Dict>> dict =
            create_dict_literal(thread, fp, reg, n_items);
        if(unlikely(dict.has_exception()))
        {
            accumulator = Value::None();
            ExceptionalTarget target =
                resolve_exceptional_frame_exit(thread, fp, pc, code_object);
            fp = target.fp;
            code_object = target.code_object;
            pc = target.interpreted_pc;
            START(0);
            COMPLETE();
        }
        accumulator = dict.value().raw_value();
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_create_class(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CreateClass).format_info(Width);
        uint32_t body_const_offset = read_operand<layout, 0>(pc);
        RegisterIndex first_arg_reg = read_operand<layout, 1>(pc);
        TValue<CodeObject> body_code = TValue<CodeObject>::from_value_assumed(
            code_object->constant_table[body_const_offset].value());

        assert(body_code.extract()->function_signature.n_parameters ==
               ClassBodyParameterCount);
        enter_code_object_frame_from_prepared_args(
            fp, pc, code_object, body_code.extract(), first_arg_reg,
            layout.length());

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_build_class(PARAMS)
    {
        Expected<Value> built_class =
            build_class_from_frame(thread, fp, code_object);
        if(unlikely(built_class.has_exception()))
        {
            ExceptionalTarget target =
                resolve_exceptional_frame_exit(thread, fp, pc, code_object);
            fp = target.fp;
            code_object = target.code_object;
            pc = target.interpreted_pc;
            START(0);
            COMPLETE();
        }
        accumulator = built_class.value();

        restore_frame_header(fp, pc, code_object);

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_check_init_returned_none(PARAMS)
    {
        START(1);
        if(unlikely(accumulator != Value::None()))
        {
            MUSTTAIL return init_returned_non_none_error(ARGS);
        }

        COMPLETE();
    }

    static ALWAYSINLINE INTERP_CC Value op_jump(PARAMS)
    {
        int16_t rel_target = read_unaligned<int16_t>(&pc[1]);
        pc += 3;
        pc += rel_target;

        START(0);
        COMPLETE();
    }

    static ALWAYSINLINE INTERP_CC Value op_jump_if_true(PARAMS)
    {
        if(unlikely((accumulator.as.integer & value_ptr_mask) != 0))
        {
            MUSTTAIL return op_truthiness_dispatch<
                TruthinessCompletion::JumpTrue>(ARGS);
        }
        const uint8_t *offset = pc + 3;
        pc += 5;
        if(accumulator.is_truthy())
            pc += read_unaligned<int16_t>(offset);
        START(0);
        COMPLETE();
    }

    static ALWAYSINLINE INTERP_CC Value op_jump_if_false(PARAMS)
    {
        if(unlikely((accumulator.as.integer & value_ptr_mask) != 0))
        {
            MUSTTAIL return op_truthiness_dispatch<
                TruthinessCompletion::JumpFalse>(ARGS);
        }
        const uint8_t *offset = pc + 3;
        pc += 5;
        if(accumulator.is_falsy())
            pc += read_unaligned<int16_t>(offset);
        START(0);
        COMPLETE();
    }

    template <DispatchTableEntry Resume>
    NOINLINE static INTERP_CC Value op_loop_safepoint_slow(PARAMS)
    {
        // The condition has not been tested yet. Resume at this same PC
        // through the ordinary handler, even if the poll was rearmed.
        accumulator = service_committed_safepoint(thread, fp, pc, code_object,
                                                  accumulator);
        MUSTTAIL return Resume(ARGS);
    }

    static INTERP_CC Value op_loop_jump(PARAMS)
    {
        if(unlikely(thread->safepoint_requested()))
            MUSTTAIL return op_loop_safepoint_slow<op_jump>(ARGS);
        MUSTTAIL return op_jump(ARGS);
    }

    static INTERP_CC Value op_loop_jump_if_true(PARAMS)
    {
        if(unlikely(thread->safepoint_requested()))
            MUSTTAIL return op_loop_safepoint_slow<op_jump_if_true>(ARGS);
        MUSTTAIL return op_jump_if_true(ARGS);
    }

    static INTERP_CC Value op_loop_jump_if_false(PARAMS)
    {
        if(unlikely(thread->safepoint_requested()))
            MUSTTAIL return op_loop_safepoint_slow<op_jump_if_false>(ARGS);
        MUSTTAIL return op_jump_if_false(ARGS);
    }

    static INTERP_CC Value op_jump_if_equal_smi(PARAMS)
    {
        int8_t expected = pc[1];
        int16_t rel_target = read_unaligned<int16_t>(&pc[2]);
        pc += 4;
        if(accumulator == Value::from_smi(expected))
        {
            pc += rel_target;
        }

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_raise_assertion_error(PARAMS)
    {
        MUSTTAIL return assertion_error(ARGS);
    }

    static INTERP_CC Value op_raise_assertion_error_with_message(PARAMS)
    {
        MUSTTAIL return assertion_error_with_message(ARGS);
    }

    static INTERP_CC Value op_raise_unwind(PARAMS)
    {
        MUSTTAIL return raise_unwind(ARGS);
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_raise_unwind_with_context(PARAMS)
    {
        MUSTTAIL return raise_unwind_with_context<Width>(ARGS);
    }

    static INTERP_CC Value op_raise_bare(PARAMS)
    {
        MUSTTAIL return raise_bare(ARGS);
    }

    template <Bytecode Op>
    [[nodiscard]] static Expected<DispatchTableEntry>
    enter_generic_call(Value &accumulator, ThreadState *thread, Value *&fp,
                       const uint8_t *&pc, void *&dispatch,
                       CodeObject *&code_object)
    {
        constexpr bool method = Op == Bytecode::CallMethodPositional ||
                                Op == Bytecode::CallMethodKeyword;
        constexpr bool keyword =
            Op == Bytecode::CallKeyword || Op == Bytecode::CallMethodKeyword;
        constexpr uint32_t call_instr_len = bytecode_length(Op);

        ResolvedCallTarget target = CL_TRY(resolve_call_with_reentry(
            thread, fp, pc, code_object, accumulator, fp[int8_t(pc[1])]));
        int32_t first_arg_reg = method ? int8_t(pc[1]) - 1 : int8_t(pc[2]);
        uint32_t n_args = pc[method ? 2 : 3];
        const bool has_receiver = !target.receiver.is_not_present();
        if constexpr(method)
        {
            // Only a split function binding can supply a saved receiver, and
            // that function resolves through the guarded fast path.
            assert(fp[first_arg_reg].is_not_present());
        }
        CallTargetDescriptor binding{target.function, {}};
        FunctionCallInlineCache positional;
        KeywordCallInlineCache named;
        if constexpr(keyword)
        {
            uint8_t keyword_names_idx = pc[method ? 5 : 6];
            CL_TRY(build_and_populate_keyword_call_cache(
                thread, nullptr, named, binding,
                code_object->constant_table[keyword_names_idx].value(),
                n_args + has_receiver, pc[method ? 4 : 5]));
        }
        else
        {
            CL_TRY(build_and_populate_positional_call_cache(
                thread, nullptr, positional, binding, n_args + has_receiver));
        }

        PositionalCallArguments args{fp + first_arg_reg - (method ? 1 : 0),
                                     n_args, target.receiver};

        if constexpr(keyword)
        {
            return Expected<DispatchTableEntry>::ok(
                enter_function_frame_from_keyword_args(
                    accumulator, thread, fp, pc, dispatch, code_object, named,
                    args, int8_t(pc[method ? 3 : 4]), pc[method ? 4 : 5],
                    pc[method ? 5 : 6], call_instr_len));
        }
        else
        {
            return Expected<DispatchTableEntry>::ok(
                enter_positional_call_from_cache(
                    accumulator, thread, fp, pc, dispatch, code_object,
                    positional, args, call_instr_len));
        }
    }

    template <Bytecode Op>
    NOINLINE static INTERP_CC Value op_call_generic(PARAMS)
    {
        DispatchTableEntry jit_entry;
        INTERP_TRY(assign_dispatch_entry(
            enter_generic_call<Op>(accumulator, thread, fp, pc, dispatch,
                                   code_object),
            jit_entry));
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_call_positional_cached(PARAMS)
    {
        static constexpr uint32_t call_instr_len = 5;
        int32_t first_arg_reg = int8_t(pc[2]);
        uint32_t n_args = pc[3];
        FunctionCallInlineCache &call_cache =
            code_object->inline_caches.function_call_caches[pc[4]];
        Value receiver =
            call_receiver(fp[int8_t(pc[1])], call_cache.receiver_binding,
                          Value::not_present());
        DispatchTableEntry jit_entry = enter_positional_call_from_cache(
            accumulator, thread, fp, pc, dispatch, code_object, call_cache,
            {fp + first_arg_reg, n_args, receiver}, call_instr_len);
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_call_positional_miss(PARAMS)
    {
        Value callable = fp[int8_t(pc[1])];
        uint8_t n_args = pc[3];
        FunctionCallInlineCache &cache =
            code_object->inline_caches.function_call_caches[pc[4]];
        std::optional<CallTargetDescriptor> target;
        INTERP_TRY(lookup_guarded_call_target(thread, callable, target));
        if(!target)
        {
            MUSTTAIL return op_call_generic<Bytecode::CallPositional>(ARGS);
        }
        INTERP_TRY(build_and_populate_positional_call_cache(
            thread, code_object, cache, *target, n_args));
        MUSTTAIL return op_call_positional_cached(ARGS);
    }

    NOINLINE static INTERP_CC Value op_call_positional_shape(PARAMS)
    {
        Value callable = fp[int8_t(pc[1])];
        uint8_t n_args = pc[3];
        const FunctionCallInlineCache &cache =
            code_object->inline_caches.function_call_caches[pc[4]];
        if(cache.guard.matches_shape(callable, n_args, cache.n_args))
        {
            MUSTTAIL return op_call_positional_cached(ARGS);
        }
        MUSTTAIL return op_call_positional_miss(ARGS);
    }

    template <OperandWidth Width>
    static INTERP_CC Value op_call_code_object(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::CallCodeObject).format_info(Width);
        uint32_t const_offset = read_operand<layout, 0>(pc);
        RegisterIndex first_arg_reg = read_operand<layout, 1>(pc);
        uint32_t n_args = read_operand<layout, 2>(pc);
        CodeObject *target_code_object = native_cast<CodeObject>(
            code_object->constant_table[const_offset].value());
        assert(n_args == target_code_object->function_signature.n_parameters);
        (void)n_args;
        enter_code_object_frame_from_prepared_args(
            fp, pc, code_object, target_code_object, first_arg_reg,
            layout.length());

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_call_positional(PARAMS)
    {
        static constexpr uint32_t call_instr_len = 5;
        int32_t callable_reg = int8_t(pc[1]);
        int32_t first_arg_reg = int8_t(pc[2]);
        uint8_t n_args = pc[3];
        uint8_t cache_idx = pc[4];
        Value fun = fp[callable_reg];
        FunctionCallInlineCache &cache =
            code_object->inline_caches.function_call_caches[cache_idx];

        if(unlikely(!cache.guard.matches_exact(fun, n_args, cache.n_args)))
        {
            MUSTTAIL return op_call_positional_shape(ARGS);
        }
        if(unlikely(cache.adaptation != FunctionCallAdaptation::FixedArity))
        {
            MUSTTAIL return op_call_positional_cached(ARGS);
        }
        DispatchTableEntry jit_entry = enter_fixed_positional_call_from_cache(
            accumulator, thread, fp, pc, dispatch, code_object, cache,
            {fp + first_arg_reg, n_args}, call_instr_len);
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <ExpandedCallCacheUse CacheUse>
    [[nodiscard]] static Expected<DispatchTableEntry>
    enter_resolved_expanded_call(Value &accumulator, ThreadState *thread,
                                 Value *&fp, const uint8_t *&pc,
                                 void *&dispatch, CodeObject *&code_object,
                                 ExpandedCallInlineCache &cache, Value receiver)
    {
        constexpr uint32_t call_instr_len =
            bytecode_length(Bytecode::CallExpanded);
        static_assert(call_instr_len ==
                      bytecode_length(Bytecode::CallMethodExpanded));
        int32_t containers_reg = int8_t(pc[2]);
        TValue<Tuple> positional =
            TValue<Tuple>::from_value_assumed(fp[containers_reg]);
        TValue<Dict> keywords =
            TValue<Dict>::from_value_assumed(fp[containers_reg - 1]);
        assert(positional.extract()->get_shape() ==
               thread->get_exact_tuple_shape());
        assert(keywords.extract()->get_shape() ==
                   thread->get_exact_dict_string_key_shape() ||
               keywords.extract()->get_shape() ==
                   thread->get_exact_dict_general_shape());
        publish_native_frame(thread, fp, code_object);
        DispatchTableEntry jit_entry = nullptr;
        CL_TRY(enter_function_frame_from_expanded_args<CacheUse>(
            accumulator, thread, fp, pc, dispatch, code_object, cache,
            ExpandedCallPositionalArguments{positional, receiver}, keywords,
            call_instr_len, jit_entry));
        return Expected<DispatchTableEntry>::ok(jit_entry);
    }

    [[nodiscard]] NOINLINE static Expected<DispatchTableEntry>
    enter_uncached_expanded_call(Value &accumulator, ThreadState *thread,
                                 Value *&fp, const uint8_t *&pc,
                                 void *&dispatch, CodeObject *&code_object,
                                 Value callable)
    {
        ResolvedCallTarget resolved = CL_TRY(resolve_call_with_reentry(
            thread, fp, pc, code_object, accumulator, callable));
        ExpandedCallInlineCache uncached;
        populate_expanded_call_cache(
            thread, nullptr, uncached,
            CallTargetDescriptor{resolved.function, {}});
        return enter_resolved_expanded_call<ExpandedCallCacheUse::Temporary>(
            accumulator, thread, fp, pc, dispatch, code_object, uncached,
            resolved.receiver);
    }

    [[nodiscard]] static Expected<DispatchTableEntry>
    enter_expanded_call(Value &accumulator, ThreadState *thread, Value *&fp,
                        const uint8_t *&pc, void *&dispatch,
                        CodeObject *&code_object)
    {
        int32_t target_reg = int8_t(pc[1]);
        Value callable = fp[target_reg];
        Value receiver = Bytecode(pc[0]) == Bytecode::CallMethodExpanded
                             ? fp[target_reg - 1]
                             : Value::not_present();
        ExpandedCallInlineCache &cache =
            code_object->inline_caches.expanded_call_caches[pc[4]];
        if(!cache.guard.matches(callable))
        {
            auto target = CL_TRY(resolve_call_target(thread, callable));
            if(!target)
            {
                assert(receiver.is_not_present());
                return enter_uncached_expanded_call(accumulator, thread, fp, pc,
                                                    dispatch, code_object,
                                                    callable);
            }
            populate_expanded_call_cache(thread, code_object, cache, *target);
        }

        receiver = call_receiver(callable, cache.receiver_binding, receiver);
        return enter_resolved_expanded_call<ExpandedCallCacheUse::CallSite>(
            accumulator, thread, fp, pc, dispatch, code_object, cache,
            receiver);
    }

    NOINLINE static INTERP_CC Value op_call_expanded(PARAMS)
    {
        DispatchTableEntry jit_entry;
        INTERP_TRY(assign_dispatch_entry(
            enter_expanded_call(accumulator, thread, fp, pc, dispatch,
                                code_object),
            jit_entry));
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_call_keyword_cached(PARAMS)
    {
        static constexpr uint32_t call_instr_len = 8;
        int32_t first_arg_reg = int8_t(pc[2]);
        uint32_t n_pos_args = pc[3];
        int32_t first_kw_value_reg = int8_t(pc[4]);
        uint8_t n_kw_args = pc[5];
        uint8_t keyword_names_idx = pc[6];
        KeywordCallInlineCache &cache =
            code_object->inline_caches.keyword_call_caches[pc[7]];
        Value receiver = call_receiver(
            fp[int8_t(pc[1])], cache.receiver_binding, Value::not_present());
        DispatchTableEntry jit_entry = enter_function_frame_from_keyword_args(
            accumulator, thread, fp, pc, dispatch, code_object, cache,
            {fp + first_arg_reg, n_pos_args, receiver}, first_kw_value_reg,
            n_kw_args, keyword_names_idx, call_instr_len);
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_call_keyword_miss(PARAMS)
    {
        Value callable = fp[int8_t(pc[1])];
        uint8_t n_pos_args = pc[3];
        uint8_t n_kw_args = pc[5];
        Value keyword_names = code_object->constant_table[pc[6]].value();
        KeywordCallInlineCache &cache =
            code_object->inline_caches.keyword_call_caches[pc[7]];
        std::optional<CallTargetDescriptor> target;
        INTERP_TRY(lookup_guarded_call_target(thread, callable, target));
        if(!target)
        {
            MUSTTAIL return op_call_generic<Bytecode::CallKeyword>(ARGS);
        }
        INTERP_TRY(build_and_populate_keyword_call_cache(
            thread, code_object, cache, *target, keyword_names, n_pos_args,
            n_kw_args));
        MUSTTAIL return op_call_keyword_cached(ARGS);
    }

    NOINLINE static INTERP_CC Value op_call_keyword_shape(PARAMS)
    {
        Value callable = fp[int8_t(pc[1])];
        uint8_t n_pos_args = pc[3];
        const KeywordCallInlineCache &cache =
            code_object->inline_caches.keyword_call_caches[pc[7]];
        if(cache.guard.matches_shape(callable, n_pos_args, cache.n_pos_args))
        {
            MUSTTAIL return op_call_keyword_cached(ARGS);
        }
        MUSTTAIL return op_call_keyword_miss(ARGS);
    }

    static INTERP_CC Value op_call_keyword(PARAMS)
    {
        static constexpr uint32_t call_instr_len = 8;
        int32_t callable_reg = int8_t(pc[1]);
        int32_t first_arg_reg = int8_t(pc[2]);
        uint8_t n_pos_args = pc[3];
        int32_t first_kw_value_reg = int8_t(pc[4]);
        uint8_t n_kw_args = pc[5];
        uint8_t keyword_names_idx = pc[6];
        uint8_t cache_idx = pc[7];
        Value fun = fp[callable_reg];
        KeywordCallInlineCache &cache =
            code_object->inline_caches.keyword_call_caches[cache_idx];

        if(unlikely(!cache.guard.matches_exact(
               fun, n_pos_args, cache.n_pos_args, cache.function != nullptr)))
        {
            MUSTTAIL return op_call_keyword_shape(ARGS);
        }

        DispatchTableEntry jit_entry = enter_function_frame_from_keyword_args(
            accumulator, thread, fp, pc, dispatch, code_object, cache,
            {fp + first_arg_reg, n_pos_args}, first_kw_value_reg, n_kw_args,
            keyword_names_idx, call_instr_len);
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <Bytecode Op>
    NOINLINE static INTERP_CC Value op_call_method_slow(PARAMS)
    {
        constexpr uint32_t call_instr_len = bytecode_length(Op);
        int32_t pair_reg = int8_t(pc[1]);
        int32_t first_arg_reg = pair_reg - 1;
        uint32_t n_user_args = pc[2];
        Value callable = fp[pair_reg];
        Value self = fp[first_arg_reg];
        uint32_t n_args = n_user_args + !self.is_not_present();

        DispatchTableEntry jit_entry;
        if constexpr(Op == Bytecode::CallMethodPositional)
        {
            FunctionCallInlineCache &cache =
                code_object->inline_caches.function_call_caches[pc[3]];
            if(unlikely(cache.n_args != n_args ||
                        !cache.guard.matches(callable)))
            {
                std::optional<CallTargetDescriptor> target;
                INTERP_TRY(
                    lookup_guarded_call_target(thread, callable, target));
                if(!target)
                {
                    MUSTTAIL return op_call_generic<Op>(ARGS);
                }
                INTERP_TRY(build_and_populate_positional_call_cache(
                    thread, code_object, cache, *target, n_args));
            }
            self = call_receiver(callable, cache.receiver_binding, self);
            jit_entry = enter_positional_call_from_cache(
                accumulator, thread, fp, pc, dispatch, code_object, cache,
                {fp + first_arg_reg - 1, n_user_args, self}, call_instr_len);
        }
        else
        {
            static_assert(Op == Bytecode::CallMethodKeyword);
            int32_t first_kw_value_reg = int8_t(pc[3]);
            uint8_t n_kw_args = pc[4];
            uint8_t keyword_names_idx = pc[5];
            KeywordCallInlineCache &cache =
                code_object->inline_caches.keyword_call_caches[pc[6]];
            if(unlikely(cache.n_pos_args != n_args ||
                        !cache.guard.matches(callable)))
            {
                Value keyword_names =
                    code_object->constant_table[keyword_names_idx].value();
                std::optional<CallTargetDescriptor> target;
                INTERP_TRY(
                    lookup_guarded_call_target(thread, callable, target));
                if(!target)
                {
                    MUSTTAIL return op_call_generic<Op>(ARGS);
                }
                INTERP_TRY(build_and_populate_keyword_call_cache(
                    thread, code_object, cache, *target, keyword_names, n_args,
                    n_kw_args));
            }
            self = call_receiver(callable, cache.receiver_binding, self);
            jit_entry = enter_function_frame_from_keyword_args(
                accumulator, thread, fp, pc, dispatch, code_object, cache,
                {fp + first_arg_reg - 1, n_user_args, self}, first_kw_value_reg,
                n_kw_args, keyword_names_idx, call_instr_len);
        }
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_call_method_positional(PARAMS)
    {
        constexpr Bytecode op = Bytecode::CallMethodPositional;
        int32_t pair_reg = int8_t(pc[1]);
        int32_t first_arg_reg = pair_reg - 1;
        uint32_t n_args = uint32_t(pc[2]) + 1;
        FunctionCallInlineCache &cache =
            code_object->inline_caches.function_call_caches[pc[3]];
        if(unlikely(
               fp[first_arg_reg].is_not_present() ||
               !cache.guard.matches_exact(fp[pair_reg], n_args, cache.n_args) ||
               cache.adaptation != FunctionCallAdaptation::FixedArity))
        {
            MUSTTAIL return op_call_method_slow<op>(ARGS);
        }
        assert(cache.receiver_binding == ReceiverBinding::None);
        DispatchTableEntry jit_entry = enter_fixed_positional_call_from_cache(
            accumulator, thread, fp, pc, dispatch, code_object, cache,
            {fp + first_arg_reg, n_args}, bytecode_length(op));
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_call_method_keyword(PARAMS)
    {
        constexpr Bytecode op = Bytecode::CallMethodKeyword;
        int32_t pair_reg = int8_t(pc[1]);
        int32_t first_arg_reg = pair_reg - 1;
        uint32_t n_pos_args = uint32_t(pc[2]) + 1;
        KeywordCallInlineCache &cache =
            code_object->inline_caches.keyword_call_caches[pc[6]];
        if(unlikely(fp[first_arg_reg].is_not_present() ||
                    !cache.guard.matches_exact(fp[pair_reg], n_pos_args,
                                               cache.n_pos_args,
                                               cache.function != nullptr)))
        {
            MUSTTAIL return op_call_method_slow<op>(ARGS);
        }
        assert(cache.receiver_binding == ReceiverBinding::None);
        DispatchTableEntry jit_entry = enter_function_frame_from_keyword_args(
            accumulator, thread, fp, pc, dispatch, code_object, cache,
            {fp + first_arg_reg, n_pos_args}, int8_t(pc[3]), pc[4], pc[5],
            bytecode_length(op));
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    template <uint32_t NUserArgs>
    static constexpr TrustedHandlerArity special_method_trusted_handler_arity()
    {
        static_assert(NUserArgs <= 2);
        if constexpr(NUserArgs == 0)
        {
            return TrustedHandlerArity::Unary;
        }
        if constexpr(NUserArgs == 1)
        {
            return TrustedHandlerArity::Binary;
        }
        return TrustedHandlerArity::Ternary;
    }

    template <uint32_t NUserArgs>
    static ALWAYSINLINE bool
    special_method_cache_matches(const OperatorInlineCache &cache, Value *fp,
                                 int32_t receiver_reg, Value receiver)
    {
        static_assert(NUserArgs <= 3);
        if(cache.trusted_handler.is_null())
        {
            return cache.matches_unary(receiver);
        }

        if constexpr(NUserArgs == 0)
        {
            return cache.matches_unary(receiver);
        }
        if constexpr(NUserArgs == 1)
        {
            return cache.matches_binary(receiver, fp[receiver_reg - 1]);
        }
        if constexpr(NUserArgs == 2)
        {
            return cache.matches_ternary(receiver, fp[receiver_reg - 1]);
        }
        return false;
    }

    template <uint32_t NUserArgs>
    static ALWAYSINLINE Value invoke_special_method_trusted_handler(
        ThreadState *thread, const OperatorInlineCache &cache, Value *fp,
        int32_t receiver_reg, Value receiver)
    {
        static_assert(NUserArgs <= 2);
        if constexpr(NUserArgs == 0)
        {
            return cache.trusted_handler.unary(thread, receiver);
        }
        if constexpr(NUserArgs == 1)
        {
            return cache.trusted_handler.binary(thread, receiver,
                                                fp[receiver_reg - 1]);
        }
        return cache.trusted_handler.ternary(
            thread, receiver, fp[receiver_reg - 1], fp[receiver_reg - 2]);
    }

    template <uint32_t NUserArgs>
    [[nodiscard]] NOINLINE static OperatorCallResult
    call_special_method_with_reentry(ThreadState *thread, Value *fp,
                                     const uint8_t *&pc,
                                     CodeObject *&code_object,
                                     Value &accumulator, int32_t receiver_reg,
                                     const AttributeReadDescriptor &descriptor)
    {
        return with_interpreter_reentry(
            thread, fp, pc, code_object, accumulator, [&] {
                return bind_and_call_special_method(
                    *thread, fp[receiver_reg], descriptor, [&](Value hook) {
                        std::array<Value, NUserArgs> args;
                        for(uint32_t i = 0; i < NUserArgs; ++i)
                        {
                            args[i] = fp[receiver_reg - 1 - int32_t(i)];
                        }
                        return thread->call_value_positional(hook, args.data(),
                                                             NUserArgs);
                    });
            });
    }

    template <uint32_t NUserArgs>
    NOINLINE static INTERP_CC Value op_call_special_method_slow(PARAMS)
    {
        static_assert(NUserArgs <= 3);
        static constexpr uint32_t call_instr_len = 6;
        int32_t receiver_reg = int8_t(pc[1]);
        uint8_t const_offset = pc[2];
        uint8_t cache_idx = pc[3];
        uint8_t missing_exception_type_idx = pc[4];
        uint8_t missing_exception_message_idx = pc[5];
        Value receiver = fp[receiver_reg];
        TValue<String> method_name = TValue<String>::from_value_assumed(
            code_object->constant_table[const_offset].value());

        Value callable;
        Value self;
        AttributeReadDescriptor descriptor =
            resolve_special_method_read_descriptor(thread, receiver,
                                                   method_name);
        MethodCallTargetStatus target_status =
            prepare_method_call_target_from_descriptor(receiver, descriptor,
                                                       callable, self);
        if(unlikely(target_status == MethodCallTargetStatus::Missing))
        {
            TValue<ClassObject> exception_type =
                TValue<ClassObject>::from_value_assumed(
                    code_object->constant_table[missing_exception_type_idx]
                        .value());
            TValue<String> message = TValue<String>::from_value_assumed(
                code_object->constant_table[missing_exception_message_idx]
                    .value());
            (void)thread->set_pending_exception_string(exception_type, message);
            ExceptionalTarget target =
                resolve_exceptional_frame_exit(thread, fp, pc, code_object);
            fp = target.fp;
            code_object = target.code_object;
            pc = target.interpreted_pc;
            START(0);
            COMPLETE();
        }
        if(unlikely(target_status ==
                        MethodCallTargetStatus::RequiresDescriptorDispatch ||
                    !has_native_layout<Function>(callable)))
        {
            OperatorCallResult call =
                call_special_method_with_reentry<NUserArgs>(
                    thread, fp, pc, code_object, accumulator, receiver_reg,
                    descriptor);
            if(unlikely(call.outcome != OperatorCallOutcome::Returned))
            {
                MUSTTAIL return propagate_pending_exception(ARGS);
            }
            accumulator = call.value;
            pc += call_instr_len;
            START(0);
            COMPLETE();
        }

        bool has_self = !self.is_not_present();
        uint32_t n_args = NUserArgs + (has_self ? 1 : 0);

        TValue<Function> function =
            TValue<Function>::from_value_assumed(callable);
        if(unlikely(
               !function.extract()->accepts_positional_only_call_arity(n_args)))
        {
            MUSTTAIL return wrong_arity_error(ARGS);
        }

        ShapeKey receiver_shape_key = ShapeKey::from_value(receiver);
        ShapeKey operand1_shape_key =
            NUserArgs == 0 ? ShapeKey::from_value(Value::not_present())
                           : ShapeKey::from_value(fp[receiver_reg - 1]);
        TrustedResolution trusted_resolution =
            TrustedResolution::no_trusted_handler_call_untrusted();
        CodeObject *target_code_object =
            function.extract()->code_object.extract();
        if constexpr(NUserArgs <= 2)
        {
            if(!self.is_not_present() &&
               target_code_object->trusted_handler_resolver != nullptr)
            {
                TrustedHandlerArity trusted_arity =
                    special_method_trusted_handler_arity<NUserArgs>();
                TrustedResolution resolution =
                    target_code_object->trusted_handler_resolver(
                        thread->get_machine(), receiver_shape_key,
                        operand1_shape_key, TrustedHandlerOperandOrder::Normal,
                        trusted_arity);
                if(resolution.kind == TrustedResolutionKind::TrustedHandler)
                {
                    assert(resolution.arity == trusted_arity);
                    trusted_resolution = resolution;
                }
            }
        }

        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if constexpr(NUserArgs <= 2)
        {
            if(trusted_resolution.has_trusted_handler())
            {
                OperatorInlineCache entry =
                    OperatorInlineCache::trusted_handler_call(
                        receiver_shape_key, operand1_shape_key,
                        trusted_resolution, descriptor.lookup_validity_cell,
                        nullptr);
                if(descriptor.is_cacheable())
                {
                    install_operator_cache(thread, code_object, cache, entry);
                }
                publish_native_frame(thread, fp, code_object);
                accumulator = invoke_special_method_trusted_handler<NUserArgs>(
                    thread, entry, fp, receiver_reg, receiver);
                if(unlikely(accumulator.is_exception_marker()))
                {
                    ExceptionalTarget target = resolve_exceptional_frame_exit(
                        thread, fp, pc, code_object);
                    fp = target.fp;
                    code_object = target.code_object;
                    pc = target.interpreted_pc;
                    START(0);
                    COMPLETE();
                }
                pc += call_instr_len;
                START(0);
                COMPLETE();
            }
        }

        FunctionCallAdaptation adaptation =
            function_call_adaptation_for_positional_call(function, n_args);
        OperatorInlineCache entry =
            OperatorInlineCache::untrusted_function_call(
                receiver_shape_key, ShapeKey::from_value(Value::not_present()),
                function.extract(), target_code_object, n_args, UINT32_MAX,
                false, !self.is_not_present(), adaptation,
                descriptor.lookup_validity_cell, nullptr);
        if(descriptor.is_cacheable())
        {
            install_operator_cache(thread, code_object, cache, entry);
        }
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object, function,
                {fp + receiver_reg - 1, NUserArgs, self}, call_instr_len,
                adaptation);
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        {
            START(0);
            COMPLETE();
        }
    }

    template <uint32_t NUserArgs>
    NOINLINE static INTERP_CC Value op_call_special_method_trusted(PARAMS)
    {
        static_assert(NUserArgs <= 2);
        static constexpr uint32_t call_instr_len = 6;
        int32_t receiver_reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[receiver_reg];
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        assert(!cache.trusted_handler.is_null());

        publish_native_frame(thread, fp, code_object);
        accumulator = invoke_special_method_trusted_handler<NUserArgs>(
            thread, cache, fp, receiver_reg, receiver);
        if(unlikely(accumulator.is_exception_marker()))
        {
            ExceptionalTarget target =
                resolve_exceptional_frame_exit(thread, fp, pc, code_object);
            fp = target.fp;
            code_object = target.code_object;
            pc = target.interpreted_pc;
            START(0);
            COMPLETE();
        }
        pc += call_instr_len;
        START(0);
        COMPLETE();
    }

    template <uint32_t NUserArgs>
    NOINLINE static INTERP_CC Value op_call_special_method_adapted(PARAMS)
    {
        static_assert(NUserArgs <= 3);
        static constexpr uint32_t call_instr_len = 6;
        int32_t receiver_reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[receiver_reg];
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        assert(cache.trusted_handler.is_null());
        assert(cache.function != nullptr);
        assert(cache.adaptation != FunctionCallAdaptation::FixedArity);

        Value self = cache.has_self ? receiver : Value::not_present();
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(cache.function),
                {fp + receiver_reg - 1, NUserArgs, self}, call_instr_len,
                cache.adaptation);
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

#define DEFINE_CALL_SPECIAL_METHOD_HANDLER(NUserArgs)                          \
    static INTERP_CC Value op_call_special_method##NUserArgs(PARAMS)           \
    {                                                                          \
        static constexpr uint32_t call_instr_len = 6;                          \
        int32_t receiver_reg = int8_t(pc[1]);                                  \
        uint8_t cache_idx = pc[3];                                             \
        Value receiver = fp[receiver_reg];                                     \
        OperatorInlineCache &cache =                                           \
            code_object->inline_caches.operator_caches[cache_idx];             \
        if(unlikely(!special_method_cache_matches<NUserArgs>(                  \
               cache, fp, receiver_reg, receiver)))                            \
        {                                                                      \
            MUSTTAIL return op_call_special_method_slow<NUserArgs>(ARGS);      \
        }                                                                      \
                                                                               \
        if(!cache.trusted_handler.is_null())                                   \
        {                                                                      \
            MUSTTAIL return op_call_special_method_trusted<NUserArgs>(ARGS);   \
        }                                                                      \
                                                                               \
        if(unlikely(cache.function == nullptr))                                \
        {                                                                      \
            MUSTTAIL return op_call_special_method_slow<NUserArgs>(ARGS);      \
        }                                                                      \
                                                                               \
        if(unlikely(cache.adaptation != FunctionCallAdaptation::FixedArity))   \
        {                                                                      \
            MUSTTAIL return op_call_special_method_adapted<NUserArgs>(ARGS);   \
        }                                                                      \
                                                                               \
        Value self = cache.has_self ? receiver : Value::not_present();         \
        DispatchTableEntry jit_entry =                                         \
            enter_function_frame_from_positional_args(                         \
                accumulator, thread, fp, pc, dispatch, code_object,            \
                TValue<Function>::from_oop(cache.function),                    \
                {fp + receiver_reg - 1, NUserArgs, self}, call_instr_len,      \
                FunctionCallAdaptation::FixedArity);                           \
        if(jit_entry != nullptr)                                               \
        {                                                                      \
            MUSTTAIL return jit_entry(ARGS);                                   \
        }                                                                      \
        START(0);                                                              \
        COMPLETE();                                                            \
    }

    DEFINE_CALL_SPECIAL_METHOD_HANDLER(0)
    DEFINE_CALL_SPECIAL_METHOD_HANDLER(1)
    DEFINE_CALL_SPECIAL_METHOD_HANDLER(2)

#undef DEFINE_CALL_SPECIAL_METHOD_HANDLER

    static INTERP_CC Value op_call_special_method3(PARAMS)
    {
        static constexpr uint32_t call_instr_len = 6;
        int32_t receiver_reg = int8_t(pc[1]);
        uint8_t cache_idx = pc[3];
        Value receiver = fp[receiver_reg];
        OperatorInlineCache &cache =
            code_object->inline_caches.operator_caches[cache_idx];
        if(unlikely(!special_method_cache_matches<3>(cache, fp, receiver_reg,
                                                     receiver) ||
                    cache.function == nullptr))
        {
            MUSTTAIL return op_call_special_method_slow<3>(ARGS);
        }
        assert(cache.trusted_handler.is_null());

        if(unlikely(cache.adaptation != FunctionCallAdaptation::FixedArity))
        {
            MUSTTAIL return op_call_special_method_adapted<3>(ARGS);
        }

        Value self = cache.has_self ? receiver : Value::not_present();
        DispatchTableEntry jit_entry =
            enter_function_frame_from_positional_args(
                accumulator, thread, fp, pc, dispatch, code_object,
                TValue<Function>::from_oop(cache.function),
                {fp + receiver_reg - 1, 3, self}, call_instr_len,
                FunctionCallAdaptation::FixedArity);
        if(jit_entry != nullptr)
        {
            MUSTTAIL return jit_entry(ARGS);
        }
        START(0);
        COMPLETE();
    }

    static ALWAYSINLINE Value *
    get_native_arg_slot(Value *fp, CodeObject *code_object, uint32_t arg_idx)
    {
        int32_t reg = int32_t(code_object->get_padded_n_parameters()) - 1 +
                      FrameHeaderSize - int32_t(arg_idx);
        return &fp[reg];
    }

    static ALWAYSINLINE Value get_native_arg(Value *fp, CodeObject *code_object,
                                             uint32_t arg_idx)
    {
        return *get_native_arg_slot(fp, code_object, arg_idx);
    }

    static INTERP_CC Value op_call_intrinsic0(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator =
            code_object->native_function_targets[target_idx].fixed0(thread);
        COMPLETE();
    }

    static INTERP_CC Value op_call_intrinsic1(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator = code_object->native_function_targets[target_idx].fixed1(
            thread, get_native_arg(fp, code_object, 0));
        COMPLETE();
    }

    static INTERP_CC Value op_call_intrinsic2(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator = code_object->native_function_targets[target_idx].fixed2(
            thread, get_native_arg(fp, code_object, 0),
            get_native_arg(fp, code_object, 1));
        COMPLETE();
    }

    static INTERP_CC Value op_call_intrinsic3(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator = code_object->native_function_targets[target_idx].fixed3(
            thread, get_native_arg(fp, code_object, 0),
            get_native_arg(fp, code_object, 1),
            get_native_arg(fp, code_object, 2));
        COMPLETE();
    }

    static INTERP_CC Value op_call_intrinsic4(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator = code_object->native_function_targets[target_idx].fixed4(
            thread, get_native_arg(fp, code_object, 0),
            get_native_arg(fp, code_object, 1),
            get_native_arg(fp, code_object, 2),
            get_native_arg(fp, code_object, 3));
        COMPLETE();
    }

    static INTERP_CC Value op_call_intrinsic5(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator = code_object->native_function_targets[target_idx].fixed5(
            thread, get_native_arg(fp, code_object, 0),
            get_native_arg(fp, code_object, 1),
            get_native_arg(fp, code_object, 2),
            get_native_arg(fp, code_object, 3),
            get_native_arg(fp, code_object, 4));
        COMPLETE();
    }

    static INTERP_CC Value op_call_intrinsic6(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator = code_object->native_function_targets[target_idx].fixed6(
            thread, get_native_arg(fp, code_object, 0),
            get_native_arg(fp, code_object, 1),
            get_native_arg(fp, code_object, 2),
            get_native_arg(fp, code_object, 3),
            get_native_arg(fp, code_object, 4),
            get_native_arg(fp, code_object, 5));
        COMPLETE();
    }

    static INTERP_CC Value op_call_intrinsic7(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        accumulator = code_object->native_function_targets[target_idx].fixed7(
            thread, get_native_arg(fp, code_object, 0),
            get_native_arg(fp, code_object, 1),
            get_native_arg(fp, code_object, 2),
            get_native_arg(fp, code_object, 3),
            get_native_arg(fp, code_object, 4),
            get_native_arg(fp, code_object, 5),
            get_native_arg(fp, code_object, 6));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension0(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension0(&ctx));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension1(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension1(
                &ctx, handle_from_rooted_slot(
                          &ctx, get_native_arg_slot(fp, code_object, 0))));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension2(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension2(
                &ctx,
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 0)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 1))));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension3(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension3(
                &ctx,
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 0)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 1)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 2))));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension4(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension4(
                &ctx,
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 0)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 1)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 2)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 3))));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension5(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension5(
                &ctx,
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 0)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 1)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 2)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 3)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 4))));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension6(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension6(
                &ctx,
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 0)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 1)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 2)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 3)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 4)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 5))));
        COMPLETE();
    }

    static INTERP_CC Value op_call_extension7(PARAMS)
    {
        START(2);
        uint8_t target_idx = pc[1];
        publish_native_frame(thread, fp, code_object);
        clover_context ctx = make_extension_context(thread, fp);
        accumulator = resolve_handle(
            code_object->native_function_targets[target_idx].extension7(
                &ctx,
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 0)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 1)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 2)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 3)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 4)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 5)),
                handle_from_rooted_slot(
                    &ctx, get_native_arg_slot(fp, code_object, 6))));
        COMPLETE();
    }

    static INTERP_CC Value op_call_runtime_intrinsic0(PARAMS)
    {
        START(2);
        RuntimeIntrinsic0 intrinsic = RuntimeIntrinsic0(pc[1]);
        switch(intrinsic)
        {
            case RuntimeIntrinsic0::Globals:
                {
                    CodeObject *caller_code_object =
                        fp[FrameHeaderReturnCodeObjectOffset]
                            .get_ptr<CodeObject>();
                    ModuleObject *caller_module =
                        caller_code_object->get_defining_module().extract();
                    accumulator =
                        thread->make_object_value<SlotDict>(caller_module)
                            .raw_value();
                    COMPLETE();
                }
            case RuntimeIntrinsic0::Locals:
                {
                    CodeObject *caller_code_object =
                        fp[FrameHeaderReturnCodeObjectOffset]
                            .get_ptr<CodeObject>();
                    if(caller_code_object->local_scope != nullptr)
                    {
                        accumulator =
                            thread->set_pending_builtin_exception_string(
                                L"NotImplementedError",
                                L"locals() is only implemented for module "
                                L"scope");
                        MUSTTAIL return propagate_pending_exception(ARGS);
                    }
                    ModuleObject *caller_module =
                        caller_code_object->get_defining_module().extract();
                    accumulator =
                        thread->make_object_value<SlotDict>(caller_module)
                            .raw_value();
                    COMPLETE();
                }
            case RuntimeIntrinsic0::ImportStar:
                {
                    publish_native_frame(thread, fp, code_object);
                    accumulator = import_star(thread, code_object, accumulator);
                    if(unlikely(accumulator.is_exception_marker()))
                    {
                        MUSTTAIL return propagate_pending_exception(ARGS);
                    }
                    COMPLETE();
                }
        }
        __builtin_unreachable();
    }

    template <OperandWidth Width> static INTERP_CC Value op_import_name(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ImportName).format_info(Width);
        START(layout.length());
        uint32_t name_idx = read_operand<layout, 0>(pc);
        uint32_t level = read_operand<layout, 1>(pc);
        Value fromlist = accumulator;
        publish_native_frame(thread, fp, code_object);
        accumulator =
            import_name_from_code(thread, code_object,
                                  TValue<String>::from_value_assumed(
                                      code_object->constant_table[name_idx]),
                                  fromlist, level);
        if(unlikely(accumulator.is_exception_marker()))
        {
            MUSTTAIL return propagate_pending_exception(ARGS);
        }
        COMPLETE();
    }

    template <OperandWidth Width> static INTERP_CC Value op_import_from(PARAMS)
    {
        constexpr auto &layout =
            bytecode_info(Bytecode::ImportFrom).format_info(Width);
        START(layout.length());
        uint32_t name_idx = read_operand<layout, 0>(pc);
        publish_native_frame(thread, fp, code_object);
        accumulator = import_from(thread, accumulator,
                                  TValue<String>::from_value_assumed(
                                      code_object->constant_table[name_idx]));
        if(unlikely(accumulator.is_exception_marker()))
        {
            MUSTTAIL return propagate_pending_exception(ARGS);
        }
        COMPLETE();
    }

    static INTERP_CC Value op_for_iter(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        int16_t rel_target = read_unaligned<int16_t>(&pc[2]);
        Value iterator_value = fp[reg];

        if(unlikely(!iterator_value.is_ptr()))
        {
            MUSTTAIL return not_iterator_error(ARGS);
        }

        Object *iterator_object = iterator_value.get_ptr();
        if(unlikely(iterator_object->native_layout_id() !=
                    NativeLayoutId::RangeIterator))
        {
            MUSTTAIL return not_iterator_error(ARGS);
        }

        RangeIterator *iterator = static_cast<RangeIterator *>(iterator_object);
        Value current = iterator->current.raw_value();
        Value stop = iterator->stop.raw_value();
        Value step = iterator->step.raw_value();

        if(unlikely(!current.is_smi() || !stop.is_smi() || !step.is_smi()))
        {
            MUSTTAIL return invalid_range_iteration_state_error(ARGS);
        }

        int64_t current_smi = current.get_smi();
        int64_t stop_smi = stop.get_smi();
        int64_t step_smi = step.get_smi();

        if(unlikely(step_smi == 0))
        {
            MUSTTAIL return invalid_range_iteration_state_error(ARGS);
        }

        bool exhausted =
            step_smi > 0 ? current_smi >= stop_smi : current_smi <= stop_smi;
        pc += 4;
        if(exhausted)
        {
            accumulator = Value::None();
            pc += rel_target;
        }
        else
        {
            accumulator = current;
            TValue<SMI> next =
                advance_range_cursor(TValue<SMI>::from_value_assumed(current),
                                     TValue<SMI>::from_value_assumed(stop),
                                     TValue<SMI>::from_value_assumed(step));
            iterator->current = next;
        }

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_for_prep_range1(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        int16_t rel_target = read_unaligned<int16_t>(&pc[2]);
        Value callable = fp[reg];
        pc += 4;
        if(callable != thread->get_machine()->get_range_builtin())
        {
            pc += rel_target;
        }
        else
        {
            TValue<SMI> stop = INTERP_TRY(try_intlike_value_to_smi(
                thread, fp[reg - 1], L"range() arguments must be integers"));
            fp[reg] = Value::from_smi(0);
            fp[reg - 1] = stop.raw_value();
        }

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_for_prep_range2(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        int16_t rel_target = read_unaligned<int16_t>(&pc[2]);
        Value callable = fp[reg];
        pc += 4;
        if(callable != thread->get_machine()->get_range_builtin())
        {
            pc += rel_target;
        }
        else
        {
            TValue<SMI> start = INTERP_TRY(try_intlike_value_to_smi(
                thread, fp[reg - 1], L"range() arguments must be integers"));
            TValue<SMI> stop = INTERP_TRY(try_intlike_value_to_smi(
                thread, fp[reg - 2], L"range() arguments must be integers"));
            fp[reg] = start.raw_value();
            fp[reg - 1] = stop.raw_value();
        }

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_for_prep_range3(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        int16_t rel_target = read_unaligned<int16_t>(&pc[2]);
        Value callable = fp[reg];
        pc += 4;
        if(callable != thread->get_machine()->get_range_builtin())
        {
            pc += rel_target;
        }
        else
        {
            TValue<SMI> start = INTERP_TRY(try_intlike_value_to_smi(
                thread, fp[reg - 1], L"range() arguments must be integers"));
            TValue<SMI> stop = INTERP_TRY(try_intlike_value_to_smi(
                thread, fp[reg - 2], L"range() arguments must be integers"));
            TValue<SMI> step = INTERP_TRY(try_intlike_value_to_smi(
                thread, fp[reg - 3], L"range() arguments must be integers"));
            if(unlikely(step.extract() == 0))
            {
                MUSTTAIL return range_zero_step_error(ARGS);
            }
            fp[reg] = start.raw_value();
            fp[reg - 1] = stop.raw_value();
            fp[reg - 2] = step.raw_value();
        }

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_for_iter_range1(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        int16_t rel_target = read_unaligned<int16_t>(&pc[2]);
        Value current = fp[reg];
        Value stop = fp[reg - 1];

        if(unlikely(!current.is_smi() || !stop.is_smi()))
        {
            MUSTTAIL return invalid_range_iteration_state_error(ARGS);
        }

        int64_t current_smi = current.get_smi();
        int64_t stop_smi = stop.get_smi();
        pc += 4;
        if(current_smi >= stop_smi)
        {
            accumulator = Value::None();
            pc += rel_target;
        }
        else
        {
            int64_t next_smi = 0;
            if(unlikely(__builtin_add_overflow(current_smi, 1, &next_smi)))
            {
                MUSTTAIL return overflow_path(ARGS);
            }
            accumulator = current;
            fp[reg] = Value::from_smi(next_smi);
        }

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_for_iter_range_step(PARAMS)
    {
        int32_t reg = int8_t(pc[1]);
        int16_t rel_target = read_unaligned<int16_t>(&pc[2]);
        Value current = fp[reg];
        Value stop = fp[reg - 1];
        Value step = fp[reg - 2];

        if(unlikely(!current.is_smi() || !stop.is_smi() || !step.is_smi()))
        {
            MUSTTAIL return invalid_range_iteration_state_error(ARGS);
        }

        int64_t current_smi = current.get_smi();
        int64_t stop_smi = stop.get_smi();
        int64_t step_smi = step.get_smi();
        if(unlikely(step_smi == 0))
        {
            MUSTTAIL return invalid_range_iteration_state_error(ARGS);
        }

        bool exhausted =
            step_smi > 0 ? current_smi >= stop_smi : current_smi <= stop_smi;
        pc += 4;
        if(exhausted)
        {
            accumulator = Value::None();
            pc += rel_target;
        }
        else
        {
            accumulator = current;
            TValue<SMI> next =
                advance_range_cursor(TValue<SMI>::from_value_assumed(current),
                                     TValue<SMI>::from_value_assumed(stop),
                                     TValue<SMI>::from_value_assumed(step));
            fp[reg] = next.raw_value();
        }

        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_return(PARAMS)
    {
        restore_frame_header(fp, pc, code_object);
        if(unlikely(thread->safepoint_requested()))
        {
            MUSTTAIL return op_committed_safepoint_with_accumulator_slow(ARGS);
        }

        START(0);
        COMPLETE();
    }

    NOINLINE static INTERP_CC Value op_return_or_raise_exception_slow(PARAMS)
    {
        if(!thread->has_pending_exception())
        {
            MUSTTAIL return exception_marker_without_pending_exception_system_error(
                ARGS);
        }

        if(thread->pending_exception_kind() ==
           PendingExceptionKind::StopIteration)
        {
            materialize_pending_stop_iteration(thread);
        }
        else if(thread->pending_exception_kind() !=
                PendingExceptionKind::Object)
        {
            MUSTTAIL return exception_marker_without_pending_exception_system_error(
                ARGS);
        }

        ExceptionalTarget target =
            resolve_exceptional_frame_exit(thread, fp, pc, code_object);
        fp = target.fp;
        code_object = target.code_object;
        pc = target.interpreted_pc;
        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_return_or_raise_exception(PARAMS)
    {
        if(unlikely(accumulator.is_exception_marker()))
        {
            MUSTTAIL return op_return_or_raise_exception_slow(ARGS);
        }

        restore_frame_header(fp, pc, code_object);
        if(unlikely(thread->safepoint_requested()))
        {
            MUSTTAIL return op_committed_safepoint_with_accumulator_slow(ARGS);
        }
        START(0);
        COMPLETE();
    }

    static INTERP_CC Value op_return_to_native(PARAMS)
    {
        thread->restore_native_caller(fp);
        return accumulator;
    }

    NOINLINE static INTERP_CC Value
    op_return_exception_marker_to_native_slow(PARAMS)
    {
        MUSTTAIL return exception_marker_native_return_without_pending_exception_system_error(
            ARGS);
    }

    static INTERP_CC Value op_return_exception_marker_to_native(PARAMS)
    {
        if(unlikely(!thread->has_pending_exception()))
        {
            MUSTTAIL return op_return_exception_marker_to_native_slow(ARGS);
        }

        thread->restore_native_caller(fp);
        return Value::exception_marker();
    }

    template <OperandWidth Width> static INTERP_CC Value op_wide(PARAMS);

    template <OperandWidth Width> constexpr DispatchTable make_dispatch_table()
    {
        DispatchTable tbl{};
        for(auto &entry: tbl.table)
            entry = raise_unknown_opcode_exception;

#define CL_BYTECODE(name, format, control_flow, compound_role, handler)        \
    if constexpr(Width == OperandWidth::Default)                               \
        tbl.table[size_t(Bytecode::name)] = handler;
#define CL_SCALED_BYTECODE(name, format, control_flow, compound_role, handler) \
    if constexpr(supports_operand_width(Bytecode::name, Width))                \
        tbl.table[size_t(Bytecode::name)] = handler<Width>;
#include "bytecode/bytecode.def"
#undef CL_SCALED_BYTECODE
#undef CL_BYTECODE

        if constexpr(Width == OperandWidth::Default)
        {
            tbl.table[size_t(Bytecode::Wide16)] = op_wide<OperandWidth::Wide16>;
            tbl.table[size_t(Bytecode::Wide32)] = op_wide<OperandWidth::Wide32>;
        }
        return tbl;
    }

    template <OperandWidth Width> static INTERP_CC Value op_wide(PARAMS)
    {
        static constexpr DispatchTable table = make_dispatch_table<Width>();
        // Keep pc at the prefix and dispatch on the original (possibly traced)
        // table again when the selected handler completes.
        auto *handler = table.table[pc[1]];
        MUSTTAIL return handler(ARGS);
    }

    constinit DispatchTable dispatch_table =
        make_dispatch_table<OperandWidth::Default>();

    enum class TraceFrameTransition
    {
        Enter,
        Resume,
        Switch,
    };

    Value *trace_previous_frame(Value *fp)
    {
        return decode_frame_payload_ptr<Value *>(
            fp[FrameHeaderPreviousFpOffset]);
    }

    TraceFrameTransition classify_trace_frame_transition(Value *previous_fp,
                                                         Value *current_fp)
    {
        if(previous_fp == nullptr ||
           trace_previous_frame(current_fp) == previous_fp)
        {
            return TraceFrameTransition::Enter;
        }
        if(trace_previous_frame(previous_fp) == current_fp)
        {
            return TraceFrameTransition::Resume;
        }
        return TraceFrameTransition::Switch;
    }

    template <typename Out>
    Out format_code_object_trace_name(Out out, CodeObject *code_object)
    {
        return format_string_contents(out, code_object->name.extract());
    }

    NOINLINE void trace_frame_transition(ThreadState *thread, Value *fp,
                                         CodeObject *code_object)
    {
        Value *previous_fp = thread->trace_interpreter_frame();
        if(previous_fp == fp)
        {
            return;
        }

        TraceFrameTransition transition =
            classify_trace_frame_transition(previous_fp, fp);
        thread->set_trace_interpreter_frame(fp);

        fmt::memory_buffer buffer;
        auto out = std::back_inserter(buffer);
        switch(transition)
        {
            case TraceFrameTransition::Enter:
                out = fmt::format_to(out, ">>> enter ");
                break;
            case TraceFrameTransition::Resume:
                out = fmt::format_to(out, "<<< resume ");
                break;
            case TraceFrameTransition::Switch:
                out = fmt::format_to(out, ">>> frame ");
                break;
        }
        out = format_code_object_trace_name(out, code_object);
        fmt::format_to(out, "\n");
        fmt::print(stderr, "{}", fmt::to_string(buffer));
    }

    NOINLINE void trace_current_instruction(CodeObject *code_object,
                                            const uint8_t *pc)
    {
        fmt::memory_buffer buffer;
        auto out = std::back_inserter(buffer);
        fmt::formatter<CodeObject> formatter;
        BytecodeInstruction instruction = decode_instruction(
            *code_object, code_object->offset_for_interpreted_pc(pc));
        formatter.disassemble_instruction(*code_object, out, instruction);
        fmt::print(stderr, "{}", fmt::to_string(buffer));
    }

    static INTERP_CC Value trace_instruction(PARAMS)
    {
        trace_frame_transition(thread, fp, code_object);
        trace_current_instruction(code_object, pc);
        auto *dispatch_fun = dispatch_table.table[*pc];
        MUSTTAIL return dispatch_fun(ARGS);
    }

    DispatchTable make_trace_dispatch_table()
    {
        DispatchTable tbl;
        for(size_t i = 0; i < BytecodeTableSize; ++i)
        {
            tbl.table[i] = trace_instruction;
        }
        return tbl;
    }

    DispatchTable trace_dispatch_table = make_trace_dispatch_table();

    extern "C" INTERP_CC Value cl_aarch64_jit_reenter_interpreter(PARAMS)
    {
        DispatchTable *active_dispatch_table =
            thread->trace_interpreter_instructions() ? &trace_dispatch_table
                                                     : &dispatch_table;
        dispatch = reinterpret_cast<void *>(active_dispatch_table);
        if(unlikely(thread->safepoint_requested()))
        {
            MUSTTAIL return op_committed_safepoint_with_accumulator_slow(ARGS);
        }

        DispatchTableEntry dispatch_fun = active_dispatch_table->table[*pc];
        MUSTTAIL return dispatch_fun(ARGS);
    }

    Value run_interpreter(Value *fp, CodeObject *code_object, uint32_t start_pc,
                          ThreadState *thread)
    {
        assert(is_stack_frame_aligned(fp));
        const uint8_t *pc = &code_object->code[start_pc];
        DispatchTable *active_dispatch_table =
            thread->trace_interpreter_instructions() ? &trace_dispatch_table
                                                     : &dispatch_table;
        void *dispatch = reinterpret_cast<void *>(active_dispatch_table);
        Value accumulator = Value::from_smi(0);  // init accumulator to 0

        // do the initial dispatch
        auto *dispatch_fun = active_dispatch_table->table[*pc];
        return dispatch_fun(ARGS);
    }

}  // namespace cl
