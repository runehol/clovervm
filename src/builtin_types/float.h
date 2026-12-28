#ifndef CL_FLOAT_H
#define CL_FLOAT_H

#include "object_model/builtin_class_registry.h"
#include "object_model/object.h"

#include <cstddef>
#include <string>

namespace cl
{
    class ModuleObject;
    class ThreadState;
    class VirtualMachine;

    class Float final : public Object
    {
    public:
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;

        static constexpr NativeLayoutId native_layout = NativeLayoutId::Float;
        static constexpr bool may_initialize_young_references = false;

        Float(ClassObject *cls, double value)
            : Object(cls, native_layout), value_(value)
        {
        }

        double value() const { return value_; }
        static size_t value_offset();

        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(Float, Object, 0);
        CL_DECLARE_STATIC_OBJECT_SIZE(Float);

    private:
        double value_;
    };

    inline size_t Float::value_offset() { return CL_OFFSETOF(Float, value_); }

    enum class FloatPowerStatus
    {
        Success,
        ZeroToNegativePower,
        ComplexResult,
        Overflow,
    };

    struct FloatPowerResult
    {
        double value = 0.0;  // Valid only when status is Success.
        FloatPowerStatus status = FloatPowerStatus::Success;
    };

    [[nodiscard]] FloatPowerResult float_power_unboxed(double base,
                                                       double exponent);
    std::wstring format_float_value(double value);
    [[nodiscard]] Value box_float(ThreadState *thread, double value);
    BuiltinClassDefinition make_float_class(VirtualMachine *vm);
    void install_float_class_methods(VirtualMachine *vm);
    void install_float_helpers(VirtualMachine *vm, ModuleObject *module);
    void install_float_python_methods(VirtualMachine *vm, ModuleObject *module);

}  // namespace cl

#endif  // CL_FLOAT_H
