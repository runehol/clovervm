#ifndef CL_HEAP_RECLAMATION_H
#define CL_HEAP_RECLAMATION_H

#include "object_model/heap_object.h"
#include "object_model/value_tags.h"

#include <absl/container/flat_hash_set.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace cl
{
    class ThreadState;

    class ReclamationRootSet
    {
    public:
        void add_if_refcounted(HeapObject *object)
        {
            if((reinterpret_cast<uintptr_t>(object) & value_ptr_mask) ==
               value_refcounted_ptr_tag)
            {
                roots.insert(object);
            }
        }

        bool contains(HeapObject *object) const
        {
            return roots.contains(object);
        }

        size_t size() const { return roots.size(); }

    private:
        absl::flat_hash_set<HeapObject *> roots;
    };

    using ThreadStateList = std::vector<std::unique_ptr<ThreadState>>;

    void collect_reclamation_roots_from_thread(ReclamationRootSet &roots,
                                               ThreadState &thread);
    ReclamationRootSet
    collect_reclamation_roots_from_threads(const ThreadStateList &threads);
#ifndef NDEBUG
    void
    validate_zero_count_tables_for_reclamation(const ThreadStateList &threads);
#endif
    // The caller supplies the complete root set before any object is reclaimed.
    void run_heap_reclamation(const ThreadStateList &threads,
                              const ReclamationRootSet &roots);

}  // namespace cl

#endif  // CL_HEAP_RECLAMATION_H
