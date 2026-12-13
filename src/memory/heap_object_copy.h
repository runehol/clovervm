#ifndef CL_HEAP_OBJECT_COPY_H
#define CL_HEAP_OBJECT_COPY_H

namespace cl
{
    class HeapObject;
    class BumpHeap;
    class StableHeap;

    // Collector-only byte copying into storage owned by destination. Both
    // arguments are required. Read the source layout before forwarding.
    // The caller verifies layout admission and C++ object lifetime, prepares
    // the destination header, publishes forwarding and repairs references.
    // Never run native destruction on an abandoned byte copy.
    HeapObject *copy_object_bytes(BumpHeap *destination,
                                  const HeapObject *source);
    HeapObject *copy_object_bytes(StableHeap *destination,
                                  const HeapObject *source);
}  // namespace cl

#endif  // CL_HEAP_OBJECT_COPY_H
