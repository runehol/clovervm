#ifndef CL_BUMP_CURSOR_H
#define CL_BUMP_CURSOR_H

#include "memory/heap_constants.h"
#include "object_model/value_tags.h"
#include "util/compiler.h"

#include <cassert>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace cl
{
    // Exclusive allocation position. The space keeps the mapping alive.
    class BumpCursor
    {
    public:
        static constexpr size_t current_offset()
        {
            return offsetof(BumpCursor, current_);
        }
        static constexpr size_t end_offset()
        {
            return offsetof(BumpCursor, end_);
        }
        BumpCursor() = default;
        BumpCursor(const BumpCursor &) = delete;
        BumpCursor &operator=(const BumpCursor &) = delete;
        BumpCursor(BumpCursor &&other) noexcept
            : current_(std::exchange(other.current_, nullptr)),
              end_(std::exchange(other.end_, nullptr))
        {
        }
        BumpCursor &operator=(BumpCursor &&other) noexcept
        {
            if(this != &other)
            {
                current_ = std::exchange(other.current_, nullptr);
                end_ = std::exchange(other.end_, nullptr);
            }
            return *this;
        }

        // Both bounds have the same tag. If the unrounded size fits,
        // rounding up to a whole granule also fits and cannot overflow.
        char *try_allocate(size_t bytes)
        {
            assert(current_ != nullptr);
            if(unlikely(bytes > static_cast<size_t>(end_ - current_)))
                return nullptr;
            char *result = current_;
            current_ += (bytes + value_ptr_granularity - 1) &
                        ~(value_ptr_granularity - 1);
            return result;
        }

        char *try_allocate_object(size_t bytes)
        {
            if(unlikely(bytes >= LargeAllocationSize))
                return nullptr;
            return try_allocate(bytes);
        }

        size_t bytes_from(const char *first) const
        {
            assert(current_ && first <= current_ && current_ <= end_);
            return static_cast<size_t>(current_ - first);
        }

    private:
        friend class SlabAllocator;
        BumpCursor(char *first, char *end) : current_(first), end_(end) {}
        char *current_ = nullptr;
        char *end_ = nullptr;
    };

    static_assert(std::is_standard_layout_v<BumpCursor>);
    static_assert(sizeof(BumpCursor) == 2 * sizeof(char *));
}  // namespace cl
#endif
