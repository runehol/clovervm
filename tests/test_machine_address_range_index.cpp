#include "runtime/machine_address_range_index.h"

#include "runtime/machine_address_internal.h"

#include <gtest/gtest.h>

namespace cl
{
    namespace
    {
        struct IndexedObject
        {
        };

        const MachineAddress base =
            detail::MachineAddressAccess::from_bits(0x100001000ull);
    }  // namespace

    TEST(MachineAddressRangeIndex, FindsHalfOpenRangesInAnyInsertionOrder)
    {
        IndexedObject a, b, c, d;
        MachineAddressRangeIndex<IndexedObject> index;
        EXPECT_EQ(nullptr, index.lookup(base));
        index.insert(base.offset_by(16), base.offset_by(20), c);
        index.insert(base.offset_by(4), base.offset_by(8), a);
        index.insert(base.offset_by(8), base.offset_by(12), b);

        EXPECT_EQ(nullptr, index.lookup(base));
        EXPECT_EQ(&a, index.lookup(base.offset_by(4)));
        EXPECT_EQ(&a, index.lookup(base.offset_by(7)));
        EXPECT_EQ(&b, index.lookup(base.offset_by(8)));
        EXPECT_EQ(nullptr, index.lookup(base.offset_by(12)));
        EXPECT_EQ(nullptr, index.lookup(base.offset_by(15)));
        EXPECT_EQ(&c, index.lookup(base.offset_by(16)));
        EXPECT_EQ(nullptr, index.lookup(base.offset_by(20)));

        index.remove(base.offset_by(8));
        EXPECT_EQ(nullptr, index.lookup(base.offset_by(8)));
        index.insert(base.offset_by(8), base.offset_by(16), d);
        EXPECT_EQ(&a, index.lookup(base.offset_by(7)));
        EXPECT_EQ(&d, index.lookup(base.offset_by(15)));
        EXPECT_EQ(&c, index.lookup(base.offset_by(16)));
    }

    TEST(MachineAddressRangeIndex, RejectsInvalidRegistrations)
    {
        IndexedObject a, b;
        MachineAddressRangeIndex<IndexedObject> index;
        const MachineAddress begin = base.offset_by(4);
        const MachineAddress end = base.offset_by(8);
        index.insert(begin, end, a);

        EXPECT_DEATH(index.insert(base, base, b), "invalid");
        EXPECT_DEATH(index.insert(end, begin, b), "invalid");
        EXPECT_DEATH(index.insert(begin, end, b), "overlapping");
        EXPECT_DEATH(index.insert(base, end.offset_by(1), b), "overlapping");
        EXPECT_DEATH(index.insert(begin.offset_by(1), end, b), "overlapping");
        EXPECT_DEATH(index.remove(begin.offset_by(1)), "missing");
    }
}  // namespace cl
