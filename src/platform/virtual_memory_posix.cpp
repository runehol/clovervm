#include "platform/virtual_memory.h"

#include <bit>
#include <cassert>
#include <cstdint>
#include <sys/mman.h>
#include <unistd.h>

namespace cl::platform
{
    void *allocate_virtual_memory(size_t size, size_t alignment)
    {
        assert(std::has_single_bit(alignment));
        static const long page_size = sysconf(_SC_PAGESIZE);
        if(page_size <= 0)
        {
            return nullptr;
        }
        const size_t page = static_cast<size_t>(page_size);
        assert(std::has_single_bit(page));

        // mmap already aligns to a page, so at most this much can precede
        // the first aligned address. Keep the middle mapped throughout.
        const size_t extra = alignment > page ? alignment - page : 0;
        const size_t padding = (size_t{0} - size) & (page - 1);
        size_t length;
        if(size == 0 || __builtin_add_overflow(size, padding + extra, &length))
        {
            return nullptr;
        }

        void *mapping = mmap(nullptr, length, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANON, -1, 0);
        if(mapping == MAP_FAILED)
        {
            return nullptr;
        }

        const size_t prefix =
            (uintptr_t{0} - reinterpret_cast<uintptr_t>(mapping)) &
            (alignment - 1);
        const size_t suffix = extra - prefix;
        char *base = static_cast<char *>(mapping) + prefix;
        if(prefix != 0)
        {
            deallocate_virtual_memory(mapping, prefix);
        }
        if(suffix != 0)
        {
            deallocate_virtual_memory(base + size + padding, suffix);
        }
        return base;
    }

    void deallocate_virtual_memory(void *base, size_t size)
    {
        const int result = munmap(base, size);
        assert(result == 0);
        (void)result;
    }
}  // namespace cl::platform
