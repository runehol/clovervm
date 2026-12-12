#include "platform/virtual_memory.h"

#include <bit>
#include <cassert>
#include <mach/mach.h>
#include <mach/mach_vm.h>

namespace cl::platform
{
    void *allocate_virtual_memory(size_t size, size_t alignment)
    {
        assert(std::has_single_bit(alignment));
        mach_vm_address_t base = 0;
        if(size == 0 ||
           mach_vm_map(mach_task_self(), &base, size, alignment - 1,
                       VM_FLAGS_ANYWHERE, MACH_PORT_NULL, 0, FALSE,
                       VM_PROT_DEFAULT, VM_PROT_DEFAULT,
                       VM_INHERIT_COPY) != KERN_SUCCESS)
        {
            return nullptr;
        }
        return reinterpret_cast<void *>(base);
    }

    void deallocate_virtual_memory(void *base, size_t size)
    {
        const kern_return_t result = mach_vm_deallocate(
            mach_task_self(), reinterpret_cast<mach_vm_address_t>(base), size);
        assert(result == KERN_SUCCESS);
        (void)result;
    }
}  // namespace cl::platform
