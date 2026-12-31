#ifndef CL_JIT_TRANSFER_STORAGE_H
#define CL_JIT_TRANSFER_STORAGE_H

#include "jit/allocation_type.h"
#include "jit/physical_location.h"
#include "runtime/fatal.h"

#include <cstdint>
#include <variant>

namespace cl::jit
{
    struct StackExtent
    {
        StackLocation location;
        uint8_t byte_width;

        friend bool operator==(StackExtent, StackExtent) = default;
    };

    using Storage = std::variant<PhysicalRegister, StackExtent>;

    // Stack storage includes the width. Register accesses share storage
    // across widths.
    inline Storage storage(AllocationType type, PhysicalLocation location)
    {
        if(location.is_register())
        {
            PhysicalRegister reg = location.reg();
            if(reg.register_class() != register_class(type))
            {
                fatal("JIT register class does not match allocation type");
            }
            return reg;
        }

        return StackExtent{location.stack(), byte_width(type)};
    }

    constexpr bool interferes(const Storage &lhs, const Storage &rhs)
    {
        const StackExtent *a = std::get_if<StackExtent>(&lhs);
        const StackExtent *b = std::get_if<StackExtent>(&rhs);
        if(!a || !b)
        {
            return lhs == rhs;
        }
        if(a->location.kind() != b->location.kind())
            return false;
        const int64_t left = a->location.byte_offset();
        const int64_t right = b->location.byte_offset();
        return left < right + b->byte_width && right < left + a->byte_width;
    }
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_STORAGE_H
