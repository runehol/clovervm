#ifndef CL_GC_EVACUATION_DESTINATIONS_H
#define CL_GC_EVACUATION_DESTINATIONS_H

#include <cstdint>

namespace cl
{
    class HeapObject;
    class BumpHeap;
    class StableHeap;
}  // namespace cl

namespace cl::gc
{
    // Borrowed, distinct spaces owned beyond the collection. Separate CloverVM
    // placement policy chooses the method, not this component or the collector.
    // Sources must be admitted, movable, non-forwarded objects outside the
    // destination mappings. Selected evacuation spaces remain frozen.
    // Copies are unpublished: no forwarding, marking, or repair.
    // The caller owns publication. Abandoned byte copies must never run
    // native destruction.
    class EvacuationDestinations
    {
    public:
        // Mixed sources need per-copy attribution. For young-only sources
        // the VM can measure the entire old heap delta once instead.
        EvacuationDestinations(BumpHeap &old, BumpHeap &values,
                               StableHeap &stable,
                               uint64_t *promoted_bytes = nullptr) noexcept
            : old_(old), values_(values), stable_(stable),
              promoted_bytes_(promoted_bytes)
        {
        }

        [[nodiscard]] HeapObject *
        copy_to_old(const HeapObject *source) noexcept;
        [[nodiscard]] HeapObject *
        copy_to_stable(const HeapObject *source) noexcept;

    private:
        BumpHeap &old_;
        BumpHeap &values_;
        StableHeap &stable_;
        uint64_t *promoted_bytes_;
    };
}  // namespace cl::gc

#endif  // CL_GC_EVACUATION_DESTINATIONS_H
