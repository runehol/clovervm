#ifndef CL_JIT_PHYSICAL_LOCATION_H
#define CL_JIT_PHYSICAL_LOCATION_H

#include "jit/physical_register.h"
#include "runtime/fatal.h"

#include <cstdint>
#include <utility>
#include <variant>

namespace cl::jit
{
    enum class StackLocationKind : uint8_t
    {
        IncomingParameter,
        FrameHeader,
        SpillSlot,
        OutgoingCallArgument,
    };

    // Signed byte displacement relative to the base of the selected stack area.
    class StackLocation
    {
    public:
        constexpr StackLocation(StackLocationKind kind, int32_t byte_offset)
            : kind_(kind), byte_offset_(byte_offset)
        {
        }

        constexpr StackLocationKind kind() const { return kind_; }
        constexpr int32_t byte_offset() const { return byte_offset_; }

        friend constexpr bool operator==(StackLocation,
                                         StackLocation) = default;

        template <typename H>
        friend H AbslHashValue(H hash, StackLocation location)
        {
            return H::combine(std::move(hash), location.kind_,
                              location.byte_offset_);
        }

    private:
        StackLocationKind kind_;
        int32_t byte_offset_;
    };

    class PhysicalLocation
    {
    public:
        static PhysicalLocation reg(PhysicalRegister reg)
        {
            return PhysicalLocation(reg);
        }

        static PhysicalLocation stack(StackLocation stack)
        {
            return PhysicalLocation(stack);
        }

        bool is_register() const
        {
            return std::holds_alternative<PhysicalRegister>(storage_);
        }

        bool is_stack() const
        {
            return std::holds_alternative<StackLocation>(storage_);
        }

        PhysicalRegister reg() const
        {
            if(!is_register())
            {
                fatal("reg() requires a register physical location");
            }
            return std::get<PhysicalRegister>(storage_);
        }

        StackLocation stack() const
        {
            if(!is_stack())
            {
                fatal("stack() requires a stack physical location");
            }
            return std::get<StackLocation>(storage_);
        }

        friend bool operator==(const PhysicalLocation &,
                               const PhysicalLocation &) = default;

        template <typename H>
        friend H AbslHashValue(H hash, const PhysicalLocation &location)
        {
            if(location.is_register())
            {
                PhysicalRegister reg = location.reg();
                return H::combine(std::move(hash), true, reg.register_class(),
                                  reg.number());
            }
            return H::combine(std::move(hash), false, location.stack());
        }

    private:
        explicit PhysicalLocation(PhysicalRegister reg) : storage_(reg) {}
        explicit PhysicalLocation(StackLocation stack) : storage_(stack) {}

        std::variant<PhysicalRegister, StackLocation> storage_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_PHYSICAL_LOCATION_H
