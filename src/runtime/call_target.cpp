#include "runtime/call_target.h"

#include "memory/scoped_root.h"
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

    static CallTargetLookup resolve_direct_call_target(Value callable)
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
                CL_TRY(cls->get_or_create_constructor_thunk());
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
    resolve_call_target(Value callable)
    {
        auto direct = CL_TRY(resolve_direct_call_target(callable));
        if(direct || !callable.is_ptr() ||
           has_native_layout<ClassObject>(callable))
        {
            return CallTargetLookup::ok(direct);
        }

        AttributeReadDescriptor lookup = resolve_special_method_read_descriptor(
            callable, interned_string(L"__call__"));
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
                                                   Value callable)
    {
        CallResolutionScope depth(thread);
        ScopedRoot callable_root(thread, HeapReferenceSlot(&callable));
        while(true)
        {
            auto direct = CL_TRY(resolve_direct_call_target(callable));
            if(direct)
            {
                return Expected<ResolvedCallTarget>::ok({direct->function});
            }
            if(has_native_layout<ClassObject>(callable))
            {
                break;  // Preserve existing class-construction dispatch.
            }

            AttributeReadDescriptor lookup =
                resolve_special_method_read_descriptor(
                    callable, interned_string(L"__call__"));
            if(!lookup.is_found())
            {
                break;
            }
            if(lookup.plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
            {
                return Expected<ResolvedCallTarget>::ok(
                    {TValue<Function>::from_value_assumed(lookup.lookup_value),
                     callable});
            }

            CL_TRY(depth.enter());
            Value next = execute_attribute_read(thread, callable, lookup);
            if(next.is_exception_marker())
            {
                return Expected<ResolvedCallTarget>::propagate_exception();
            }
            assert(!next.is_not_present());
            callable = next;
        }
        return Expected<ResolvedCallTarget>::raise_exception(
            L"TypeError", L"object is not callable");
    }

    CallResolutionScope::CallResolutionScope(ThreadState &thread)
        : thread_(thread), initial_depth_(thread.call_resolution_depth_)
    {
    }

    CallResolutionScope::~CallResolutionScope()
    {
        thread_.call_resolution_depth_ = initial_depth_;
    }

    Expected<void> CallResolutionScope::enter()
    {
        // Both iterative hops and nested interpreter entries consume this
        // budget. The latter also grow the native stack.
        constexpr uint32_t max_resolution_depth = 128;
        if(thread_.call_resolution_depth_ >= max_resolution_depth)
        {
            return Expected<void>::raise_exception(
                L"RecursionError",
                L"maximum callable resolution depth exceeded");
        }
        ++thread_.call_resolution_depth_;
        return Expected<void>::ok();
    }
}  // namespace cl
