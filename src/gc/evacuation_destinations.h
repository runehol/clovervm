#ifndef CL_GC_EVACUATION_DESTINATIONS_H
#define CL_GC_EVACUATION_DESTINATIONS_H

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
    // Copies are unpublished: no forwarding, marking, RC traffic, or repair.
    // The caller owns publication and must never destroy/release abandoned
    // byte copies. The temporary C++ lifetime exception documented by
    // copy_object_bytes still applies. This does not enable runtime movement.
    class EvacuationDestinations
    {
    public:
        EvacuationDestinations(BumpHeap &old, StableHeap &non_moving) noexcept
            : old_(old), non_moving_(non_moving)
        {
        }

        [[nodiscard]] HeapObject *
        copy_to_old(const HeapObject *source) noexcept;
        [[nodiscard]] HeapObject *
        copy_to_non_moving(const HeapObject *source) noexcept;

    private:
        BumpHeap &old_;
        StableHeap &non_moving_;
    };
}  // namespace cl::gc

#endif  // CL_GC_EVACUATION_DESTINATIONS_H
