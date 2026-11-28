#include "runtime/call_target.h"

#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "runtime/runtime_helpers.h"
#include "util/result.h"
#include <optional>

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

    Expected<CallTargetDescriptor> resolve_call_target(Value callable)
    {
        auto direct = CL_TRY(resolve_direct_call_target(callable));
        if(direct)
        {
            return Expected<CallTargetDescriptor>::ok(*direct);
        }
        if(!callable.is_ptr() || has_native_layout<ClassObject>(callable))
        {
            return Expected<CallTargetDescriptor>::raise_exception(
                L"TypeError", L"object is not callable");
        }

        AttributeReadDescriptor lookup = resolve_special_method_read_descriptor(
            callable, interned_string(L"__call__"));
        if(lookup.is_found() &&
           lookup.plan.kind == AttributeReadPlanKind::BindFunctionReceiver &&
           lookup.is_cacheable())
        {
            return Expected<CallTargetDescriptor>::ok(CallTargetDescriptor{
                TValue<Function>::from_value_assumed(lookup.lookup_value),
                CallTargetGuard::receiver_shape(
                    callable.get_ptr<Object>()->get_shape(),
                    lookup.lookup_validity_cell),
                ReceiverBinding::PrependCallable});
        }
        return Expected<CallTargetDescriptor>::raise_exception(
            L"TypeError", L"object is not callable");
    }

}  // namespace cl
