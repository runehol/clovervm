#ifndef CL_JIT_RESOLVED_LOCATION_H
#define CL_JIT_RESOLVED_LOCATION_H

#include "jit/physical_register.h"
#include "runtime/fatal.h"

#include <cstdint>
#include <utility>
#include <variant>

namespace cl::jit
{
    // Signed byte displacement from the managed frame pointer.
    class StackOffset
    {
    public:
        explicit constexpr StackOffset(int32_t byte_offset)
            : byte_offset_(byte_offset)
        {
        }

        constexpr int32_t byte_offset() const { return byte_offset_; }

        friend constexpr bool operator==(StackOffset, StackOffset) = default;

    private:
        int32_t byte_offset_;
    };

    class ResolvedLocation
    {
    public:
        static ResolvedLocation reg(PhysicalRegister reg)
        {
            return ResolvedLocation(reg);
        }

        static ResolvedLocation stack(StackOffset offset)
        {
            return ResolvedLocation(offset);
        }

        bool is_register() const
        {
            return std::holds_alternative<PhysicalRegister>(storage_);
        }

        bool is_stack() const
        {
            return std::holds_alternative<StackOffset>(storage_);
        }

        PhysicalRegister reg() const
        {
            if(!is_register())
                fatal("reg() requires a register resolved location");
            return std::get<PhysicalRegister>(storage_);
        }

        StackOffset stack() const
        {
            if(!is_stack())
                fatal("stack() requires a stack resolved location");
            return std::get<StackOffset>(storage_);
        }

        friend bool operator==(const ResolvedLocation &,
                               const ResolvedLocation &) = default;

        template <typename H>
        friend H AbslHashValue(H hash, const ResolvedLocation &location)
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
        explicit ResolvedLocation(PhysicalRegister reg) : storage_(reg) {}
        explicit ResolvedLocation(StackOffset offset) : storage_(offset) {}

        std::variant<PhysicalRegister, StackOffset> storage_;
    };
}  // namespace cl::jit

#endif  // CL_JIT_RESOLVED_LOCATION_H
