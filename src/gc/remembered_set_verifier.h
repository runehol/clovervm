#ifndef CL_GC_REMEMBERED_SET_VERIFIER_H
#define CL_GC_REMEMBERED_SET_VERIFIER_H

#include "memory/heap_reference_slot.h"
#include "memory/native_layout_descriptor.h"

#include <absl/container/flat_hash_set.h>

namespace cl::gc
{
    class RememberedSet;

    // Read-only GraphMarker adapter for one stop-the-world pass. Index all
    // sets before adding roots. A record alone never makes its owner live.
    class RememberedSetVerifier
    {
    public:
        using Object = HeapObject;
        using Slot = HeapReferenceSlot;

        void add_remembered_set(const RememberedSet &set);
        bool try_mark(Object *object);

        template <typename Visitor>
        void visit_reference_slots(Object *owner, Visitor &&visit)
        {
            visit_strong_reference_slots(owner, [&](Slot slot) {
                check_edge(owner, slot.load_pointer(), Edge::Strong);
                visit(slot);
            });
            verify_weak_references(owner);
        }

    private:
        enum class Edge
        {
            Strong,
            Weak
        };
        static void check_edge(Object *owner, Object *target, Edge edge);
        static void verify_weak_references(Object *owner);

        absl::flat_hash_set<Object *> remembered_;
        absl::flat_hash_set<Object *> visited_;
    };
}  // namespace cl::gc

#endif  // CL_GC_REMEMBERED_SET_VERIFIER_H
