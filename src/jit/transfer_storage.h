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
        int64_t byte_offset;
        uint8_t byte_width;

        friend bool operator==(StackExtent, StackExtent) = default;
    };

    using Storage = std::variant<PhysicalRegister, StackExtent>;

    // Keep the original PhysicalLocation for emission. Only dependencies
    // and interference ignore the stack kind and register access width.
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

        // Frame offsets count eight-byte slots, even for narrower accesses.
        constexpr int64_t slot_bytes = 8;
        return StackExtent{location.stack().frame_offset() * slot_bytes,
                           byte_width(type)};
    }

    constexpr bool interferes(const Storage &lhs, const Storage &rhs)
    {
        const StackExtent *a = std::get_if<StackExtent>(&lhs);
        const StackExtent *b = std::get_if<StackExtent>(&rhs);
        if(!a || !b)
        {
            return lhs == rhs;
        }
        return a->byte_offset < b->byte_offset + b->byte_width &&
               b->byte_offset < a->byte_offset + a->byte_width;
    }
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_STORAGE_H
