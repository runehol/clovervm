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
        LocalOrTemporary,
        OutgoingCallArgument,
        SpillSlot,
    };

    // Signed byte displacement from the managed frame pointer.
    class StackLocation
    {
    public:
        constexpr StackLocation(StackLocationKind kind, int32_t byte_offset)
            : kind_(kind), byte_offset_(byte_offset)
        {
        }

        constexpr StackLocationKind kind() const { return kind_; }
        constexpr int32_t byte_offset() const { return byte_offset_; }

        constexpr bool aliases(const StackLocation &other) const
        {
            return byte_offset_ == other.byte_offset_;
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

        bool aliases(const PhysicalLocation &other) const
        {
            if(is_register() && other.is_register())
            {
                return reg() == other.reg();
            }
            if(is_stack() && other.is_stack())
            {
                return stack().aliases(other.stack());
            }
            return false;
        }

        // Published assignments must preserve the stack kind even when
        // two locations alias the same frame cell.
        bool exactly_matches(const PhysicalLocation &other) const
        {
            return aliases(other) &&
                   (!is_stack() || stack().kind() == other.stack().kind());
        }

        friend bool operator==(const PhysicalLocation &lhs,
                               const PhysicalLocation &rhs)
        {
            return lhs.aliases(rhs);
        }

        template <typename H>
        friend H AbslHashValue(H hash, const PhysicalLocation &location)
        {
            if(location.is_register())
            {
                PhysicalRegister reg = location.reg();
                return H::combine(std::move(hash), true, reg.register_class(),
                                  reg.number());
            }
            return H::combine(std::move(hash), false,
                              location.stack().byte_offset());
        }

    private:
        explicit PhysicalLocation(PhysicalRegister reg) : storage_(reg) {}
        explicit PhysicalLocation(StackLocation stack) : storage_(stack) {}

        std::variant<PhysicalRegister, StackLocation> storage_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_PHYSICAL_LOCATION_H
