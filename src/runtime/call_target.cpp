#include "runtime/call_target.h"

#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"
#include "util/result.h"

namespace cl
{
    using CallTargetLookup = Expected<std::optional<CallTargetDescriptor>>;

    static CallTargetLookup resolve_direct_call_target(ThreadState *thread,
                                                       Value callable)
    {
        if(has_native_layout<Function>(callable))
        {
            return CallTargetLookup::ok(CallTargetDescriptor{
                TValue<Function>::from_value_assumed(callable),
                CallTargetGuard::exact(callable.get_ptr<Object>())});
        }
        if(has_native_layout<ClassObject>(callable))
        {
            auto *cls = native_cast<ClassObject>(callable);
            ConstructorThunkLookup constructor =
                CL_TRY(cls->get_or_create_constructor_thunk(thread));
            if(constructor.is_found())
            {
                return CallTargetLookup::ok(CallTargetDescriptor{
                    TValue<Function>::from_oop(constructor.thunk),
                    CallTargetGuard::exact(cls, constructor.lookup_cell)});
            }
        }
        return CallTargetLookup::ok(std::nullopt);
    }

    Expected<std::optional<CallTargetDescriptor>>
    resolve_call_target(ThreadState *thread, Value callable)
    {
        auto direct = CL_TRY(resolve_direct_call_target(thread, callable));
        if(direct || !callable.is_ptr() ||
           has_native_layout<ClassObject>(callable))
        {
            return CallTargetLookup::ok(direct);
        }

        AttributeReadDescriptor lookup = resolve_special_method_read_descriptor(
            thread, callable, thread->dunder_name(DunderName::Call));
        if(lookup.is_found() &&
           lookup.plan.kind == AttributeReadPlanKind::BindFunctionReceiver &&
           lookup.is_cacheable())
        {
            return CallTargetLookup::ok(CallTargetDescriptor{
                TValue<Function>::from_value_assumed(lookup.lookup_value),
                CallTargetGuard::receiver_shape(
                    callable.get_ptr<Object>()->get_shape(),
                    lookup.lookup_validity_cell),
                ReceiverBinding::PrependCallable});
        }
        return CallTargetLookup::ok(std::nullopt);
    }

    Expected<ResolvedCallTarget> resolve_call_slow(ThreadState &thread,
                                                   Value initial_callable)
    {
        StackRoot<> callable(&thread, initial_callable);
        while(true)
        {
            auto direct =
                CL_TRY(resolve_direct_call_target(&thread, callable.value()));
            if(direct)
            {
                return Expected<ResolvedCallTarget>::ok({direct->function});
            }
            if(has_native_layout<ClassObject>(callable.value()))
            {
                break;  // Preserve existing class-construction dispatch.
            }

            AttributeReadDescriptor lookup =
                resolve_special_method_read_descriptor(
                    &thread, callable.value(),
                    thread.dunder_name(DunderName::Call));
            if(!lookup.is_found())
            {
                break;
            }
            if(lookup.plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
            {
                return Expected<ResolvedCallTarget>::ok(
                    {TValue<Function>::from_value_assumed(lookup.lookup_value),
                     callable.value()});
            }

            Value next =
                execute_attribute_read(thread, callable.value(), lookup);
            if(next.is_exception_marker())
            {
                return Expected<ResolvedCallTarget>::propagate_exception(
                    &thread);
            }
            assert(!next.is_not_present());
            callable = next;
        }
        return Expected<ResolvedCallTarget>::raise_exception(
            &thread, L"TypeError", L"object is not callable");
    }
}  // namespace cl
