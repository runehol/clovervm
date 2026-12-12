#ifndef CL_GC_STABLE_SPACES_H
#define CL_GC_STABLE_SPACES_H

#include <span>
#include <vector>

namespace cl
{
    class StableHeap;
}

namespace cl::gc
{
    // Borrows distinct heaps for one collection. Keep the heaps alive and
    // quiescent during both walks. Slabs acquired between walks join the
    // next collection.
    class StableSpaces
    {
    public:
        explicit StableSpaces(std::span<StableHeap *const> heaps);
        ~StableSpaces();

        StableSpaces(const StableSpaces &) = delete;
        StableSpaces &operator=(const StableSpaces &) = delete;

    private:
        std::vector<StableHeap *> heaps_;
    };
}  // namespace cl::gc

#endif  // CL_GC_STABLE_SPACES_H
