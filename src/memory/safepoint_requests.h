#ifndef CL_SAFEPOINT_REQUESTS_H
#define CL_SAFEPOINT_REQUESTS_H

#include "util/compiler.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace cl
{
    enum class SafepointAction : uint8_t
    {
        AllocationPressure,
        ExplicitMinorCollection,
        ExplicitFullCollection,
        // Enter the safepoint handler without requesting a collection.
        TestPoll,
        Count
    };

    enum class CollectionKind : uint8_t
    {
        Minor,
        Full
    };

    class SafepointRequests
    {
    public:
        // The hot poll only checks for work. It does not synchronize
        // requesters.
        ALWAYSINLINE bool pending() const
        {
            return pending_.load(std::memory_order_relaxed);
        }

        void request(SafepointAction action)
        {
            assert(action < SafepointAction::Count);
            actions_[size_t(action)].store(true, std::memory_order_relaxed);
            pending_.store(true, std::memory_order_release);
        }

        // Inspect and clear only after synchronizing with all requesters.
        // They must remain quiescent through clear(). The VM currently
        // services requests synchronously on its single mutator.
        bool requested(SafepointAction action) const
        {
            assert(action < SafepointAction::Count);
            return actions_[size_t(action)].load(std::memory_order_relaxed);
        }

        void clear()
        {
            for(auto &action: actions_)
                action.store(false, std::memory_order_relaxed);
            pending_.store(false, std::memory_order_relaxed);
        }

        // Exercise a poll without scheduling any work.
        void request_poll_for_testing() { request(SafepointAction::TestPoll); }

        std::atomic<bool> *pending_address_for_testing() { return &pending_; }

    private:
        std::atomic<bool> pending_{false};
        std::array<std::atomic<bool>, size_t(SafepointAction::Count)>
            actions_{};
    };
}  // namespace cl

#endif  // CL_SAFEPOINT_REQUESTS_H
