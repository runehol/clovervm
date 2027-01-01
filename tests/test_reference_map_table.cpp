#include "runtime/reference_map_table.h"

#include "runtime/machine_address_internal.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>

namespace cl
{
    namespace
    {
        const MachineAddress pc =
            detail::MachineAddressAccess::from_bits(0x100001000ull);
    }

    TEST(ReferenceMapTable, SortsContinuationsAndBorrowsWordPayloads)
    {
        ReferenceMapTableBuilder builder;
        ASSERT_TRUE(builder.add(pc.offset_by(8), std::array{-1, 4}, 4));
        ASSERT_TRUE(builder.add(pc, {}));
        ASSERT_TRUE(builder.add(pc.offset_by(12), {}, 1u << 31));
        ASSERT_TRUE(builder.add(pc.offset_by(4), std::array{-33, -1, -32}));
        const ReferenceMapTable table = builder.finalize();
        EXPECT_FALSE(table.empty());
        ASSERT_EQ(4u, table.entries().size());
        EXPECT_EQ(pc, table.entries().front().pc);
        for(const ReferenceMapEntry &entry: table.entries())
            EXPECT_EQ(table.lookup(entry.pc), entry.map);
        EXPECT_TRUE(builder.finalize().empty());
        ASSERT_TRUE(builder.add(pc, {}, 1));
        const ReferenceMapTable next = builder.finalize();
        EXPECT_EQ(1u, decode_reference_map(next.lookup(pc)).register_mask);

        EXPECT_EQ(0u, *table.lookup(pc));
        EXPECT_EQ(0x0002ffffu, *table.lookup(pc.offset_by(4)));
        EXPECT_EQ(0x80010004u, *table.lookup(pc.offset_by(8)));
        EXPECT_EQ(0x80000000u, *table.lookup(pc.offset_by(12)));

        const ReferenceMapView empty = decode_reference_map(table.lookup(pc));
        EXPECT_EQ(0, empty.highest_slot);
        EXPECT_EQ(0u, empty.register_mask);
        EXPECT_TRUE(empty.stack_bitmap.empty());

        const ReferenceMapView stack =
            decode_reference_map(table.lookup(pc.offset_by(4)));
        EXPECT_EQ(-1, stack.highest_slot);
        EXPECT_EQ(0u, stack.register_mask);
        ASSERT_EQ(2u, stack.stack_bitmap.size());
        EXPECT_EQ(0x80000001u, stack.stack_bitmap[0]);
        EXPECT_EQ(1u, stack.stack_bitmap[1]);

        const ReferenceMapView mixed =
            decode_reference_map(table.lookup(pc.offset_by(8)));
        EXPECT_EQ(4, mixed.highest_slot);
        EXPECT_EQ(4u, mixed.register_mask);
        ASSERT_EQ(1u, mixed.stack_bitmap.size());
        EXPECT_EQ(0x21u, mixed.stack_bitmap[0]);

        const ReferenceMapView regs =
            decode_reference_map(table.lookup(pc.offset_by(12)));
        EXPECT_EQ(1u << 31, regs.register_mask);
        EXPECT_TRUE(regs.stack_bitmap.empty());
    }

    TEST(ReferenceMapTable, DecodesStandaloneRecord)
    {
        // Register bit 31 and stack slots -32768 and -32800.
        constexpr uint32_t record[] = {0x80028000u, 0x80000000u, 1, 1};
        const ReferenceMapView view = decode_reference_map(record);
        EXPECT_EQ(-32768, view.highest_slot);
        EXPECT_EQ(1u << 31, view.register_mask);
        EXPECT_EQ(record + 2, view.stack_bitmap.data());
        EXPECT_EQ(2u, view.stack_bitmap.size());
    }

    TEST(ReferenceMapTable, RejectsUnrepresentableMapsBeforeAppending)
    {
        ReferenceMapTableBuilder builder;
        for(int32_t slot: {-32769, 32768})
        {
            auto result = builder.add(pc, std::array{slot});
            ASSERT_FALSE(result);
            EXPECT_EQ(ReferenceMapError::TooLarge, result.error());
        }
        EXPECT_FALSE(builder.add(
            pc, std::array{0, std::numeric_limits<int32_t>::min()}));
        constexpr int32_t width = 32767 * 32;
        EXPECT_FALSE(builder.add(pc, std::array{0, -width}, 1));
        ASSERT_TRUE(builder.add(pc, std::array{0, 1 - width}, 1));
        const ReferenceMapTable table = builder.finalize();
        const auto view = decode_reference_map(table.lookup(pc));
        ASSERT_EQ(32767u, view.stack_bitmap.size());
        EXPECT_EQ(1u << 31, view.stack_bitmap.back());
    }

    TEST(ReferenceMapTable, RequiresUniqueExactPC)
    {
        ReferenceMapTableBuilder builder;
        ASSERT_TRUE(builder.add(pc, {}));
        ASSERT_TRUE(builder.add(pc.offset_by(8), {}));
        const MachineAddress other = pc.offset_by(1ull << 32);
        ASSERT_TRUE(builder.add(other, {}, 1));
        const ReferenceMapTable table = builder.finalize();
        EXPECT_EQ(0u, decode_reference_map(table.lookup(pc)).register_mask);
        EXPECT_EQ(1u, decode_reference_map(table.lookup(other)).register_mask);
        EXPECT_EQ(nullptr, table.lookup(pc.offset_by(4)));
        EXPECT_EQ(nullptr, table.lookup(other.offset_by(1)));
        EXPECT_EQ(nullptr, ReferenceMapTable{}.lookup(pc));
        ASSERT_TRUE(builder.add(pc, {}));
        ASSERT_TRUE(builder.add(pc, {}));
        EXPECT_DEATH(builder.finalize(), "duplicate reference map");
    }
}  // namespace cl
