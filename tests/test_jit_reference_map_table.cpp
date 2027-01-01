#include "jit/aarch64_assembler.h"
#include "jit/aarch64_cfg_emitter.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit/resolved_location.h"
#include "jit_code_cache_test_support.h"
#include "runtime/machine_address_internal.h"
#include "runtime/reference_map_table.h"
#include "runtime/trusted_handler.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace cl::jit
{
    namespace
    {
        const MachineAddress pc =
            cl::detail::MachineAddressAccess::from_bits(0x100001000ull);
    }

    TEST(ReferenceMapBindings, BindsReturnPCsAfterRelaxationAndPoolRetry)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(
            session,
            {ReferenceMap{{ResolvedLocation::stack(StackOffset(-8))}},
             ReferenceMap{{ResolvedLocation::reg({RegisterClass::GPR, 2}),
                           ResolvedLocation::stack(StackOffset(-32))}},
             ReferenceMap{}});
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto poll = builder.emplace_instruction<PollWithRefMapInstruction>(
            entry, ReferenceMapId(1));
        auto target = erase_trusted_handler_target(
            +[](ThreadState *, Value v) { return v; });
        auto call =
            builder.emplace_instruction<NativeCallWithRefMapInstruction>(
                entry, std::array{TaggedValueRef(value)},
                NativeCallTarget{target,
                                 TrustedHandlerEffects::MayEnterSafepoint},
                ReferenceMapId(0));
        auto empty = builder.emplace_instruction<PollWithRefMapInstruction>(
            entry, ReferenceMapId(2));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        const ControlFlowGraph *graph = builder.finalize();

        // Force a pool retry. The calls exercise layout only and never execute.
        test_support::CacheAndPlatform fixture(16, 2 * 1024 * 1024);
        const auto attempt = [&](AArch64ValuePoolMode mode) {
            AArch64MacroAssembler assembler(mode);
            ReferenceMapBindings bindings;
            assembler.emitter().add_value_to_constant_pool(Value::None());
            const MachineAddress near_target =
                cl::detail::MachineAddressAccess::from_bits(0x10000100);
            assembler.bl(near_target);
            bindings.bind(assembler, assembler.emitter().make_label(),
                          poll.reference_map_id());
            assembler.bl(cl::detail::MachineAddressAccess::from_bits(
                0x1234000000005678));
            bindings.bind(assembler, assembler.emitter().make_label(),
                          call.reference_map_id());
            assembler.bl(near_target);
            bindings.bind(assembler, assembler.emitter().make_label(),
                          empty.reference_map_id());
            assembler.emit_ret();

            auto allocation = assembler.emitter().finalize(*fixture.cache);
            if(mode == AArch64ValuePoolMode::NearLiteral)
            {
                ASSERT_FALSE(allocation);
                EXPECT_EQ(JitCodeError::PoolOutOfRange, allocation.error());
                return;
            }
            ASSERT_TRUE(allocation);
            ASSERT_EQ(32u, allocation.value().encoded_code_size());
            const MachineAddress base =
                allocation.value().code.execute_address();
            auto table = bindings.finalize(*graph, assembler, base);
            ASSERT_TRUE(table);

            // A direct BL, four address-building instructions and BLR, then BL.
            const auto first =
                decode_reference_map(table.value().lookup(base.offset_by(4)));
            EXPECT_EQ(-4, first.highest_slot);
            EXPECT_EQ(4u, first.register_mask);
            ASSERT_EQ(1u, first.stack_bitmap.size());
            EXPECT_EQ(1u, first.stack_bitmap[0]);
            const auto second =
                decode_reference_map(table.value().lookup(base.offset_by(24)));
            EXPECT_EQ(-1, second.highest_slot);
            EXPECT_EQ(0u, second.register_mask);
            ASSERT_EQ(1u, second.stack_bitmap.size());
            EXPECT_EQ(1u, second.stack_bitmap[0]);
            const auto last =
                decode_reference_map(table.value().lookup(base.offset_by(28)));
            EXPECT_TRUE(last.stack_bitmap.empty());
            EXPECT_EQ(0u, last.register_mask);
        };
        attempt(AArch64ValuePoolMode::NearLiteral);
        attempt(AArch64ValuePoolMode::FarPageRelative);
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
        const auto empty = decode_reference_map(table.lookup(pc));
        EXPECT_EQ(0u, empty.register_mask);
        EXPECT_TRUE(empty.stack_bitmap.empty());
        const auto regs = decode_reference_map(table.lookup(pc.offset_by(4)));
        EXPECT_EQ(1u | (1u << 20), regs.register_mask);
        EXPECT_TRUE(regs.stack_bitmap.empty());
        const auto stack = decode_reference_map(table.lookup(pc.offset_by(8)));
        EXPECT_EQ(-1, stack.highest_slot);
        EXPECT_EQ(0u, stack.register_mask);
        ASSERT_EQ(1u, stack.stack_bitmap.size());
        EXPECT_EQ(1u, stack.stack_bitmap[0]);
        const auto mixed = decode_reference_map(table.lookup(pc.offset_by(12)));
        EXPECT_EQ(4, mixed.highest_slot);
        EXPECT_EQ(1u | (1u << 20), mixed.register_mask);
        ASSERT_EQ(1u, mixed.stack_bitmap.size());
        EXPECT_EQ(1u | (1u << 5) | (1u << 8), mixed.stack_bitmap[0]);
    }
}  // namespace cl::jit
