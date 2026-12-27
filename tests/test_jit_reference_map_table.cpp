#include "jit/aarch64_cfg_emitter.h"
#include "jit/machine_address_internal.h"
#include "jit/reference_map_table.h"
#include "jit/resolved_location.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>

namespace cl::jit
{
    namespace
    {
        const MachineAddress pc =
            detail::MachineAddressAccess::from_bits(0x100001000ull);
    }

    TEST(JitReferenceMapTable, EncodesAArch64ResolvedRoots)
    {
        ReferenceMapTableBuilder builder;
        const auto x0 = ResolvedLocation::reg({RegisterClass::GPR, 0});
        const auto x20 = ResolvedLocation::reg({RegisterClass::GPR, 20});
        const auto spill = ResolvedLocation::stack(StackOffset(-8));
        const auto incoming = ResolvedLocation::stack(StackOffset(32));
        const auto outgoing = ResolvedLocation::stack(StackOffset(-32));
        const auto too_large = ResolvedLocation::stack(StackOffset(32768 * 8));
        const auto result =
            add_aarch64_reference_map(builder, pc, std::array{too_large});
        ASSERT_FALSE(result);
        EXPECT_EQ(JitCodeError::ReferenceMapTooLarge, result.error());

        ASSERT_TRUE(add_aarch64_reference_map(builder, pc, {}));
        ASSERT_TRUE(add_aarch64_reference_map(builder, pc.offset_by(4),
                                              std::array{x0, x20}));
        ASSERT_TRUE(add_aarch64_reference_map(builder, pc.offset_by(8),
                                              std::array{spill}));
        ASSERT_TRUE(add_aarch64_reference_map(
            builder, pc.offset_by(12),
            std::array{x20, incoming, spill, outgoing, x0}));
        const ReferenceMapTable table = builder.finalize();
        const auto empty = table.lookup(pc);
        EXPECT_EQ(0u, empty.register_mask);
        EXPECT_TRUE(empty.stack_bitmap.empty());
        const auto regs = table.lookup(pc.offset_by(4));
        EXPECT_EQ(1u | (1u << 20), regs.register_mask);
        EXPECT_TRUE(regs.stack_bitmap.empty());
        const auto stack = table.lookup(pc.offset_by(8));
        EXPECT_EQ(-1, stack.highest_slot);
        EXPECT_EQ(0u, stack.register_mask);
        ASSERT_EQ(1u, stack.stack_bitmap.size());
        EXPECT_EQ(1u, stack.stack_bitmap[0]);
        const auto mixed = table.lookup(pc.offset_by(12));
        EXPECT_EQ(4, mixed.highest_slot);
        EXPECT_EQ(1u | (1u << 20), mixed.register_mask);
        ASSERT_EQ(1u, mixed.stack_bitmap.size());
        EXPECT_EQ(1u | (1u << 5) | (1u << 8), mixed.stack_bitmap[0]);
    }

    TEST(JitReferenceMapTable, SortsContinuationsAndBorrowsWordPayloads)
    {
        ReferenceMapTableBuilder builder;
        ASSERT_TRUE(builder.add(pc.offset_by(8), std::array{-1, 4}, 4));
        ASSERT_TRUE(builder.add(pc, {}));
        ASSERT_TRUE(builder.add(pc.offset_by(12), {}, 1u << 31));
        ASSERT_TRUE(builder.add(pc.offset_by(4), std::array{-33, -1, -32}));
        const ReferenceMapTable table = builder.finalize();
        EXPECT_FALSE(table.empty());
        EXPECT_TRUE(builder.finalize().empty());

        const ReferenceMapView empty = table.lookup(pc);
        EXPECT_EQ(0, empty.highest_slot);
        EXPECT_EQ(0u, empty.register_mask);
        EXPECT_TRUE(empty.stack_bitmap.empty());

        const ReferenceMapView stack = table.lookup(pc.offset_by(4));
        EXPECT_EQ(-1, stack.highest_slot);
        EXPECT_EQ(0u, stack.register_mask);
        ASSERT_EQ(2u, stack.stack_bitmap.size());
        EXPECT_EQ(0x80000001u, stack.stack_bitmap[0]);
        EXPECT_EQ(1u, stack.stack_bitmap[1]);

        const ReferenceMapView mixed = table.lookup(pc.offset_by(8));
        EXPECT_EQ(4, mixed.highest_slot);
        EXPECT_EQ(4u, mixed.register_mask);
        ASSERT_EQ(1u, mixed.stack_bitmap.size());
        EXPECT_EQ(0x21u, mixed.stack_bitmap[0]);

        const ReferenceMapView regs = table.lookup(pc.offset_by(12));
        EXPECT_EQ(1u << 31, regs.register_mask);
        EXPECT_TRUE(regs.stack_bitmap.empty());
    }

    TEST(JitReferenceMapTable, RejectsUnrepresentableMapsBeforeAppending)
    {
        ReferenceMapTableBuilder builder;
        for(int32_t slot: {-32769, 32768})
        {
            auto result = builder.add(pc, std::array{slot});
            ASSERT_FALSE(result);
            EXPECT_EQ(JitCodeError::ReferenceMapTooLarge, result.error());
        }
        EXPECT_FALSE(builder.add(
            pc, std::array{0, std::numeric_limits<int32_t>::min()}));
        constexpr int32_t width = 32767 * 32;
        EXPECT_FALSE(builder.add(pc, std::array{0, -width}, 1));
        ASSERT_TRUE(builder.add(pc, std::array{0, 1 - width}, 1));
        const ReferenceMapTable table = builder.finalize();
        const auto view = table.lookup(pc);
        ASSERT_EQ(32767u, view.stack_bitmap.size());
        EXPECT_EQ(1u << 31, view.stack_bitmap.back());
    }

    TEST(JitReferenceMapTable, RequiresUniqueExactPC)
    {
        ReferenceMapTableBuilder builder;
        ASSERT_TRUE(builder.add(pc, {}));
        ASSERT_TRUE(builder.add(pc.offset_by(8), {}));
        const ReferenceMapTable table = builder.finalize();
        EXPECT_DEATH(table.lookup(pc.offset_by(4)),
                     "missing JIT reference map");
        ASSERT_TRUE(builder.add(pc, {}));
        ASSERT_TRUE(builder.add(pc, {}));
        EXPECT_DEATH(builder.finalize(), "duplicate JIT reference map");
    }
}  // namespace cl::jit
