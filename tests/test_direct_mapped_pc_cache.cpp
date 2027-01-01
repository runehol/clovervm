#include "runtime/direct_mapped_pc_cache.h"

#include "runtime/machine_address_internal.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <thread>

namespace cl
{
    namespace
    {
        // The high two product bits are 01 for both PCs.
        const MachineAddress a =
            detail::MachineAddressAccess::from_bits(0x1000);
        const MachineAddress b = a.offset_by(8);
    }  // namespace

    TEST(DirectMappedPcCache, EmptyAndExactHitsSkipSlowLookup)
    {
        static_assert(sizeof(DirectMappedPcCache<uint32_t, 1024>) == 16384);
        DirectMappedPcCache<int, 4> cache;
        const int value = 0;
        auto unexpected = [](MachineAddress) -> const int * {
            ADD_FAILURE() << "unexpected slow lookup";
            return nullptr;
        };
        EXPECT_EQ(nullptr, cache.lookup(a, unexpected));
        cache.publish(a, &value);
        EXPECT_EQ(&value, cache.lookup(a, unexpected));
        EXPECT_EQ(nullptr, cache.lookup(a.offset_by(4), unexpected));
    }

    TEST(DirectMappedPcCache, CollisionsAndTombstonesNeverRefill)
    {
        DirectMappedPcCache<int, 4> cache;
        const int first = 1, second = 2;
        int calls = 0;
        auto slow = [&](MachineAddress pc) {
            ++calls;
            return pc == a ? &first : nullptr;
        };
        cache.publish(a, &first);
        cache.publish(b, &second);
        EXPECT_EQ(&first, cache.lookup(a, slow));
        EXPECT_EQ(&first, cache.lookup(a, slow));
        EXPECT_EQ(&second, cache.lookup(b, slow));
        EXPECT_EQ(2, calls);

        cache.unpublish(b, &second);
        EXPECT_EQ(&first, cache.lookup(a, slow));
        EXPECT_EQ(nullptr, cache.lookup(b, slow));
        EXPECT_EQ(&first, cache.lookup(a, slow));
        EXPECT_EQ(5, calls);

        cache.publish(a, &first);
        EXPECT_EQ(&first, cache.lookup(a, slow));
        EXPECT_EQ(5, calls);
    }

    TEST(DirectMappedPcCache, OnlyUnpublishesTheMatchingPair)
    {
        DirectMappedPcCache<int, 4> cache;
        const int old_value = 1, replacement = 2;
        cache.publish(a, &old_value);
        cache.publish(b, &replacement);
        cache.unpublish(a, &old_value);
        cache.unpublish(a, &replacement);
        cache.unpublish(b, &old_value);
        EXPECT_EQ(&replacement,
                  cache.lookup(b, [](MachineAddress) { return nullptr; }));
    }

    TEST(DirectMappedPcCache, ParallelReadersLeaveCollisionsAndTombstonesIntact)
    {
        DirectMappedPcCache<int, 4> cache;
        const int first = 1, second = 2;
        cache.publish(a, &first);
        cache.publish(b, &second);
        auto read = [&] {
            int calls = 0;
            for(int i = 0; i < 100; ++i)
                EXPECT_EQ(&first, cache.lookup(a, [&](MachineAddress) {
                    ++calls;
                    return &first;
                }));
            EXPECT_EQ(100, calls);
        };
        auto readers = [&] {
            std::thread worker(read);
            read();
            worker.join();
        };
        readers();
        cache.unpublish(b, &second);
        readers();
    }

    TEST(DirectMappedPcCache, RejectsReservedKeysAndNullValues)
    {
        DirectMappedPcCache<int, 4> cache;
        const int value = 1;
        for(uintptr_t key: {uintptr_t{0}, UINTPTR_MAX})
            EXPECT_DEATH(
                cache.publish(detail::MachineAddressAccess::from_bits(key),
                              &value),
                "invalid PC cache entry");
        EXPECT_DEATH(cache.publish(a, nullptr), "invalid PC cache entry");
    }
}  // namespace cl
