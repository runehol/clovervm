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
        DirectMappedPcCache<const int *, 4> cache;
        const int value = 0;
        auto unexpected = [](MachineAddress) -> const int * {
            ADD_FAILURE() << "unexpected slow lookup";
            return nullptr;
        };
        EXPECT_EQ(nullptr, cache.lookup(a, unexpected));
        cache.publish(a, &value);
        EXPECT_EQ(&value, cache.lookup(a, unexpected));
        EXPECT_EQ(nullptr, cache.lookup(a.offset_by(4), unexpected));
        cache.publish(b, nullptr);
        EXPECT_EQ(nullptr, cache.lookup(b, unexpected));
        EXPECT_EQ(&value,
                  cache.lookup(a, [&](MachineAddress) { return &value; }));
        cache.unpublish(b, nullptr);
        EXPECT_EQ(&value,
                  cache.lookup(b, [&](MachineAddress) { return &value; }));
    }

    TEST(DirectMappedPcCache, CollisionsAndTombstonesNeverRefill)
    {
        DirectMappedPcCache<const int *, 4> cache;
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
        struct Payload
        {
            int first;
            int second;

            bool operator==(const Payload &) const = default;
        };
        DirectMappedPcCache<Payload, 4> cache;
        auto miss = [](MachineAddress) { return Payload{}; };
        EXPECT_EQ(Payload{}, cache.lookup(a, miss));

        const Payload published{1, 2};
        cache.publish(a, published);
        cache.publish(b, published);
        cache.unpublish(a, published);
        cache.unpublish(b, {1, 3});
        cache.unpublish(b, {3, 2});
        EXPECT_EQ(published, cache.lookup(b, miss));
        cache.unpublish(b, published);
        EXPECT_EQ(Payload{}, cache.lookup(b, miss));
    }

    TEST(DirectMappedPcCache, ParallelReadersLeaveCollisionsAndTombstonesIntact)
    {
        DirectMappedPcCache<const int *, 4> cache;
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

    TEST(DirectMappedPcCache, RejectsReservedKeys)
    {
        DirectMappedPcCache<const int *, 4> cache;
        const int value = 1;
        for(uintptr_t key: {uintptr_t{0}, UINTPTR_MAX})
            EXPECT_DEATH(
                cache.publish(detail::MachineAddressAccess::from_bits(key),
                              &value),
                "invalid PC cache entry");
    }
}  // namespace cl
