#include "jit/bytecode_state.h"

#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using TestRef = uint32_t;

        struct StateFixture
        {
            StateFixture()
            {
                code_object = context.compile_file(L"pass\n");
                code_object->function_signature.n_parameters = 3;
                code_object->n_locals = 2;
                code_object->n_temporaries = 3;
            }

            test::VmTestContext context;
            CodeObject *code_object = nullptr;
        };

        BytecodeValueLocation parameter(const CodeObject &, uint32_t index)
        {
            return BytecodeValueLocation::stack_slot(parameter_register(index));
        }
        BytecodeValueLocation local(const CodeObject &, uint32_t index)
        {
            return BytecodeValueLocation::stack_slot(local_register(index));
        }
        BytecodeValueLocation temporary(const CodeObject &code, uint32_t index)
        {
            return BytecodeValueLocation::stack_slot(
                local_register(code.n_locals + index));
        }

        BytecodeState<TestRef>
        make_entry_state(const BytecodeStateTracker<TestRef> &tracker)
        {
            std::array<TestRef, 3> parameters = {10, 11, 12};
            std::array<TestRef, FrameAboveFpSlots> frame_header = {20, 21};
            return tracker.make_entry_state(
                std::span<const TestRef>(parameters),
                std::span<const TestRef>(frame_header), 80, 90, 99);
        }
    }  // namespace

    TEST(JitBytecodeState, InitializesEverySemanticEntryLocation)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        BytecodeState<TestRef> state = make_entry_state(tracker);

        EXPECT_EQ(
            80u, tracker.value_at(state, BytecodeValueLocation::accumulator()));
        EXPECT_EQ(10u,
                  tracker.value_at(state, parameter(*fixture.code_object, 0)));
        EXPECT_EQ(12u,
                  tracker.value_at(state, parameter(*fixture.code_object, 2)));
        EXPECT_EQ(90u, tracker.value_at(state, local(*fixture.code_object, 0)));
        EXPECT_EQ(90u, tracker.value_at(state, local(*fixture.code_object, 1)));
        EXPECT_EQ(99u,
                  tracker.value_at(state, temporary(*fixture.code_object, 0)));
        EXPECT_EQ(99u,
                  tracker.value_at(state, temporary(*fixture.code_object, 2)));

        std::span<const TestRef> values = tracker.values(state);
        EXPECT_EQ(80u, values[BytecodeStateOrder::AccumulatorPosition]);
        EXPECT_EQ(21u, values[4]);
        EXPECT_EQ(20u, values[5]);
    }

    TEST(JitBytecodeState, ContinuationSnapshotCapturesExplicitValues)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        auto state = make_entry_state(tracker);
        const auto &order = tracker.order();
        constexpr TestRef result = 101, continuation = 102, saved = 103,
                          empty = 104;
        auto retry = tracker.continuation_snapshot_values(state, result,
                                                          continuation, saved);
        ASSERT_EQ(order.snapshot_size(), retry.size());
        EXPECT_EQ(result, retry[BytecodeStateOrder::AccumulatorPosition]);
        EXPECT_EQ(continuation, retry[order.continuation_position()]);
        EXPECT_EQ(saved, retry[order.saved_operand_position()]);

        auto ordinary = tracker.snapshot_values(state, empty);
        ASSERT_EQ(order.snapshot_size(), ordinary.size());
        EXPECT_EQ(80u, ordinary[BytecodeStateOrder::AccumulatorPosition]);
        EXPECT_EQ(empty, ordinary[order.continuation_position()]);
        EXPECT_EQ(empty, ordinary[order.saved_operand_position()]);
        EXPECT_EQ(order.size(), tracker.block_arguments(state).size());
        EXPECT_EQ(order.size() + 2, ordinary.size());
    }

    TEST(JitBytecodeState, UsesCanonicalDescendingStackOrder)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        const BytecodeStateOrder &order = tracker.order();

        constexpr int32_t offsets[] = {4, 3, 2, 1, 0, -5, -6, -7, -8, -9};
        EXPECT_EQ(1 + std::size(offsets), order.size());
        EXPECT_EQ(4, order.highest_frame_offset());
        EXPECT_EQ(-9, order.lowest_frame_offset());
        EXPECT_EQ(0u, order.position_for(BytecodeValueLocation::accumulator()));
        for(size_t i = 0; i < std::size(offsets); ++i)
        {
            EXPECT_EQ(offsets[i], order.frame_offset_at(i + 1));
            EXPECT_EQ(i + 1, order.position_for_frame_offset(offsets[i]));
        }
    }

    TEST(JitBytecodeState, MapsOnlyTemporarySlotsToTemporaryIndices)
    {
        StateFixture fixture;
        const CodeObject &code = *fixture.code_object;
        BytecodeStateOrder order(code);

        EXPECT_FALSE(order.is_temporary(BytecodeValueLocation::accumulator()));
        EXPECT_FALSE(order.is_temporary(parameter(code, 0)));
        EXPECT_FALSE(order.is_temporary(local(code, 1)));
        EXPECT_FALSE(order.is_temporary(BytecodeValueLocation::stack_slot(
            order.lowest_frame_offset() - 1)));
        for(uint32_t i = 0; i < code.n_temporaries; ++i)
        {
            BytecodeValueLocation slot = temporary(code, i);
            ASSERT_TRUE(order.is_temporary(slot));
            EXPECT_EQ(i, order.temporary_index(slot));
            EXPECT_EQ(order.first_temporary_position() + i,
                      order.position_for(slot));
        }
    }

    TEST(JitBytecodeState, ZeroParameterOrderStartsAtHighestFrameHeaderSlot)
    {
        StateFixture fixture;
        fixture.code_object->function_signature.n_parameters = 0;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        const BytecodeStateOrder &order = tracker.order();

        EXPECT_EQ(FrameHeaderCompiledReturnPcOffset,
                  order.highest_frame_offset());
        EXPECT_EQ(8u, order.size());
        EXPECT_EQ(FrameHeaderCompiledReturnPcOffset, order.frame_offset_at(1));
        EXPECT_EQ(FrameHeaderPreviousFpOffset, order.frame_offset_at(2));
        EXPECT_EQ(-5, order.frame_offset_at(3));
    }

    TEST(JitBytecodeState, ReadsSourcesBeforeApplyingMultipleResults)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        BytecodeState<TestRef> state = make_entry_state(tracker);

        std::array<BytecodeValueLocation, 3> sources = {
            BytecodeValueLocation::accumulator(),
            parameter(*fixture.code_object, 1), local(*fixture.code_object, 0)};
        std::vector<TestRef> inputs = tracker.read(
            state, std::span<const BytecodeValueLocation>(sources));
        EXPECT_EQ((std::vector<TestRef>{80, 11, 90}), inputs);

        std::array<BytecodeValueLocation, 3> destinations = {
            parameter(*fixture.code_object, 1), local(*fixture.code_object, 0),
            BytecodeValueLocation::accumulator()};
        std::array<TestRef, 3> results = {101, 102, 103};
        tracker.write(state,
                      std::span<const BytecodeValueLocation>(destinations),
                      std::span<const TestRef>(results));

        EXPECT_EQ(101u,
                  tracker.value_at(state, parameter(*fixture.code_object, 1)));
        EXPECT_EQ(102u,
                  tracker.value_at(state, local(*fixture.code_object, 0)));
        EXPECT_EQ(103u, tracker.value_at(state,
                                         BytecodeValueLocation::accumulator()));
    }

    TEST(JitBytecodeState, PreservesReferenceIdentityForAliasingUpdates)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        BytecodeState<TestRef> state = make_entry_state(tracker);

        std::array<BytecodeValueLocation, 1> source = {
            parameter(*fixture.code_object, 0)};
        std::vector<TestRef> result =
            tracker.read(state, std::span<const BytecodeValueLocation>(source));
        std::array<BytecodeValueLocation, 1> destination = {
            BytecodeValueLocation::accumulator()};
        tracker.write(state,
                      std::span<const BytecodeValueLocation>(destination),
                      std::span<const TestRef>(result));

        EXPECT_EQ(
            10u, tracker.value_at(state, BytecodeValueLocation::accumulator()));
    }

    TEST(JitBytecodeState, ReplacesEveryOccurrenceOfAValue)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        BytecodeState<TestRef> state = make_entry_state(tracker);

        tracker.replace_value(state, 99, 77);

        EXPECT_EQ(
            80u, tracker.value_at(state, BytecodeValueLocation::accumulator()));
        EXPECT_EQ(77u,
                  tracker.value_at(state, temporary(*fixture.code_object, 0)));
        EXPECT_EQ(77u,
                  tracker.value_at(state, temporary(*fixture.code_object, 2)));
        EXPECT_EQ(10u,
                  tracker.value_at(state, parameter(*fixture.code_object, 0)));
    }

    TEST(JitBytecodeState, CopiesStatesIndependently)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        BytecodeState<TestRef> original = make_entry_state(tracker);
        BytecodeState<TestRef> copy = original;

        std::array<BytecodeValueLocation, 1> destination = {
            temporary(*fixture.code_object, 1)};
        std::array<TestRef, 1> result = {77};
        tracker.write(copy, std::span<const BytecodeValueLocation>(destination),
                      std::span<const TestRef>(result));

        EXPECT_EQ(99u, tracker.value_at(original,
                                        temporary(*fixture.code_object, 1)));
        EXPECT_EQ(77u,
                  tracker.value_at(copy, temporary(*fixture.code_object, 1)));
    }

    TEST(JitBytecodeState, RoundTripsBlockTransferOrder)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        std::array<TestRef, 11> parameters = {1, 2, 3, 4,  5, 6,
                                              7, 8, 9, 10, 11};

        BytecodeState<TestRef> state = tracker.make_state_from_block_parameters(
            std::span<const TestRef>(parameters));
        std::span<const TestRef> arguments = tracker.block_arguments(state);

        EXPECT_EQ((std::vector<TestRef>(parameters.begin(), parameters.end())),
                  (std::vector<TestRef>(arguments.begin(), arguments.end())));
        EXPECT_EQ(
            1u, tracker.value_at(state, BytecodeValueLocation::accumulator()));
        EXPECT_EQ(2u,
                  tracker.value_at(state, parameter(*fixture.code_object, 2)));
        EXPECT_EQ(8u, tracker.value_at(state, local(*fixture.code_object, 1)));
        EXPECT_EQ(11u,
                  tracker.value_at(state, temporary(*fixture.code_object, 2)));
    }

    TEST(JitBytecodeState, ExportsOnlyCanonicalPrefixes)
    {
        StateFixture fixture;
        BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
        std::array<TestRef, 11> parameters = {1, 2, 3, 4,  5, 6,
                                              7, 8, 9, 10, 11};
        BytecodeState<TestRef> state = tracker.make_state_from_block_parameters(
            std::span<const TestRef>(parameters));

        std::span<const TestRef> prefix = tracker.prefix(state, 8);
        EXPECT_EQ((std::vector<TestRef>{1, 2, 3, 4, 5, 6, 7, 8}),
                  (std::vector<TestRef>(prefix.begin(), prefix.end())));
    }

    TEST(JitBytecodeState, RejectsInvalidLocationsAndArities)
    {
        EXPECT_DEATH(
            ([] {
                StateFixture fixture;
                BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
                std::array<TestRef, 2> parameters = {1, 2};
                std::array<TestRef, FrameAboveFpSlots> frame_header = {20, 21};
                (void)tracker.make_entry_state(
                    std::span<const TestRef>(parameters),
                    std::span<const TestRef>(frame_header), 80, 90, 99);
            }()),
            "wrong parameter count");

        EXPECT_DEATH(
            ([] {
                StateFixture fixture;
                BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
                std::array<TestRef, 3> parameters = {1, 2, 3};
                std::array<TestRef, 3> frame_header = {20, 21, 22};
                (void)tracker.make_entry_state(
                    std::span<const TestRef>(parameters),
                    std::span<const TestRef>(frame_header), 80, 90, 99);
            }()),
            "wrong frame-header size");

        EXPECT_DEATH(
            ([] {
                StateFixture fixture;
                BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
                BytecodeState<TestRef> state = make_entry_state(tracker);
                (void)tracker.value_at(state,
                                       BytecodeValueLocation::stack_slot(-4));
            }()),
            "frame offset is outside the state order");

        EXPECT_DEATH(
            ([] {
                StateFixture fixture;
                BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
                BytecodeState<TestRef> state = make_entry_state(tracker);
                std::array<BytecodeValueLocation, 1> destinations = {
                    parameter(*fixture.code_object, 0)};
                std::span<const TestRef> no_results;
                tracker.write(
                    state, std::span<const BytecodeValueLocation>(destinations),
                    no_results);
            }()),
            "mismatched destination and result counts");

        EXPECT_DEATH(
            ([] {
                StateFixture fixture;
                BytecodeStateTracker<TestRef> tracker(*fixture.code_object);
                std::array<TestRef, 9> parameters = {1, 2, 3, 4, 5, 6, 7, 8, 9};
                (void)tracker.make_state_from_block_parameters(
                    std::span<const TestRef>(parameters));
            }()),
            "block state has the wrong parameter count");
    }

}  // namespace cl::jit
