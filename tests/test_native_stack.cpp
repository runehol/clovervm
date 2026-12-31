#include "builtin_types/float.h"
#include "bytecode/code_object_builder.h"
#include "memory/managed_frame_roots.h"
#include "runtime/native_stack.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <iterator>

using namespace cl;

TEST(NativeStack, RewritesBothFramesAndSkipsPadding)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<native-walk>"));
    builder.n_parameters() = 1;
    builder.n_positional_parameters() = 1;
    builder.function_signature().n_pos_or_kw_parameters = 1;
    {
        CodeObjectBuilder::TemporaryReg temporary(builder, 1);
    }
    CodeObject *layout = builder.finalize().value();
    TValue<Float> original(thread.make_object_value<Float>(1));
    TValue<Float> replacement(thread.make_object_value<Float>(2));

    // Each frame has one parameter and one temporary, both padded.
    alignas(FrameAlignmentBytes) Value stack[20];
    Value *end = std::end(stack);
    ASSERT_EQ(layout->interpreter_above_fp_slots, 4u);
    ASSERT_EQ(layout->interpreter_below_fp_slots, 6u);
    Value *outer = layout->interpreter_frame_pointer(end);
    Value *inner =
        layout->interpreter_frame_pointer(layout->interpreter_frame_low(outer));
    for(Value *fp: {inner, outer})
    {
        fp[FrameHeaderCodeObjectOffset] = Value::from_oop(layout);
        fp[FrameHeaderSavedOperandOffset] = original.raw_value();
        fp[parameter_register(0)] = original.raw_value();
        fp[parameter_register(1)] = original.raw_value();
        fp[local_register(0)] = original.raw_value();
        fp[local_register(1)] = original.raw_value();
    }
    inner[0] = encode_frame_payload_ptr(outer);
    inner[1] = encode_frame_payload_ptr(&cl_interpreter_resume);
    outer[0] = encode_frame_payload_ptr(end);
    outer[1] = encode_frame_payload_ptr(&cl_outermost_return);

    NativeStackWalk walk{inner, &cl_interpreter_marker,
                         reinterpret_cast<uintptr_t>(stack),
                         reinterpret_cast<uintptr_t>(end)};
    unsigned visited = 0;
    visit_native_stack_root_slots(walk, [&](HeapReferenceSlot slot) {
        ++visited;
        if(slot.load_pointer() == original.extract())
            slot.rewrite_pointer(replacement.extract());
        else
            EXPECT_EQ(slot.load_pointer(), layout);
    });
    EXPECT_EQ(visited, 8u);
    for(Value *fp: {inner, outer})
    {
        EXPECT_EQ(fp[parameter_register(0)], replacement.raw_value());
        EXPECT_EQ(fp[FrameHeaderSavedOperandOffset], replacement.raw_value());
        EXPECT_EQ(fp[local_register(0)], replacement.raw_value());
        EXPECT_EQ(fp[parameter_register(1)], original.raw_value());
        EXPECT_EQ(fp[local_register(1)], original.raw_value());
    }
}

TEST(NativeStackDeathTest, RejectsBrokenLinks)
{
    alignas(FrameAlignmentBytes) Value record[2];
    record[1] = encode_frame_payload_ptr(&cl_recursive_return);
    NativeStackWalk walk{record, &cl_recursive_return,
                         reinterpret_cast<uintptr_t>(record),
                         reinterpret_cast<uintptr_t>(std::end(record))};
    auto visit = [](Value *, const Value *, const Value *) {};
    record[0] = encode_frame_payload_ptr(record);
    EXPECT_DEATH(walk.visit_interpreted_frames(visit), "");
    record[0] = encode_frame_payload_ptr(std::end(record));
    EXPECT_DEATH(walk.visit_interpreted_frames(visit), "");
}
