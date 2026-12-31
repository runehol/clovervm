#include "builtin_types/float.h"
#include "bytecode/code_object_builder.h"
#include "gc_test_helpers.h"
#include "memory/managed_frame_roots.h"
#include "memory/root.h"
#include "test_helpers.h"
#include "thread_roots.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>

using namespace cl;

namespace
{
    void rewrite_published(ThreadState &thread, HeapObject *original,
                           HeapObject *replacement)
    {
        thread.visit_published_root_slots([&](HeapReferenceSlot slot) {
            if(slot.load_pointer() == original)
            {
                slot.rewrite_pointer(replacement);
            }
        });
    }

    struct AccumulatorRewrite
    {
        CodeObject *replacement;
        bool rewrote = false;
    };

    void rewrite_at_safepoint(void *opaque, ThreadState *thread, Value,
                              Value *fp, CodeObject *code, uint32_t pc_offset,
                              const PublishedFrameState &record)
    {
        auto &state = *static_cast<AccumulatorRewrite *>(opaque);
        EXPECT_EQ(Value::from_oop(code),
                  record.active_code_object_or_not_present);
        EXPECT_EQ(fp, record.frame_pointer);
        EXPECT_EQ(code->interpreted_pc_for_offset(pc_offset), record.resume_pc);
        Value accumulator = record.accumulator_or_not_present;
        if(!has_native_layout<Float>(accumulator) ||
           accumulator.get_ptr<Float>()->value() != 37.25)
        {
            return;
        }
        Float *original = accumulator.get_ptr<Float>();
        auto rewrite = [&](HeapReferenceSlot slot) {
            if(slot.load_pointer() == original)
            {
                slot.rewrite_pointer(state.replacement);
            }
        };
        visit_managed_frame_root_slots(*thread, record, rewrite);
        thread->visit_published_root_slots(rewrite);
        EXPECT_EQ(Value::from_oop(state.replacement),
                  record.accumulator_or_not_present);
        state.rewrote = true;
    }
}  // namespace

TEST(PublishedRoots, IdlePublicationStartsAtSentinel)
{
    test::VmTestContext context;
    ThreadState &thread = *context.vm().make_new_thread();
    Value *sentinel = thread.clover_frame_sentinel();
    const PublishedFrameState &record = thread.published_frame();
    EXPECT_EQ(sentinel, record.frame_pointer);
    EXPECT_EQ(nullptr, record.resume_pc);
    EXPECT_TRUE(record.active_code_object_or_not_present.is_not_present());
    EXPECT_TRUE(record.accumulator_or_not_present.is_not_present());
    visit_managed_frame_root_slots(thread, record, [](HeapReferenceSlot) {
        ADD_FAILURE() << "idle frame slot";
    });
}

TEST(PublishedRoots, FrameVisitorRewritesAliasedCellsAndSkipsPadding)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<frame-root-test>"));
    builder.n_parameters() = 1;
    builder.n_positional_parameters() = 1;
    builder.function_signature().n_pos_or_kw_parameters = 1;
    {
        CodeObjectBuilder::TemporaryReg temporary(builder, 1);
    }
    CodeObject *layout = builder.finalize().value();
    Value *fp =
        layout->interpreter_frame_pointer(thread.clover_frame_sentinel());
    thread.link_native_entry_frame(fp, layout);
    fp[-6] = Value::not_present();
    TValue<Float> original(thread.make_object_value<Float>(1));
    TValue<Float> replacement(thread.make_object_value<Float>(2));
    Value &parameter = fp[parameter_register(0)];
    parameter = original.raw_value();
    // A stale reference in the alignment word must neither be traced nor
    // repaired.
    Value &padding = fp[parameter_register(1)];
    padding = original.raw_value();
    fp[-5] = original.raw_value();

    size_t visited = 0;
    size_t rewritten = 0;
    visit_managed_frame_root_slots(
        thread, PublishedFrameState::native_frame(fp, Value::from_oop(layout)),
        [&](HeapReferenceSlot slot) {
            ++visited;
            if(slot.load_pointer() == original.extract())
            {
                slot.rewrite_pointer(replacement.extract());
                ++rewritten;
            }
        });

    EXPECT_EQ(4u,
              visited);  // Parameter, temporary, saved operand and own code.
    EXPECT_EQ(2u, rewritten);
    EXPECT_EQ(replacement.raw_value(), parameter);
    EXPECT_EQ(replacement.raw_value(), fp[-5]);
    EXPECT_EQ(Value::not_present(), fp[-6]);
    EXPECT_EQ(original.raw_value(), padding);
    EXPECT_EQ(
        thread.clover_frame_sentinel(),
        decode_frame_payload_ptr<Value *>(fp[FrameHeaderPreviousFpOffset]));
}

TEST(PublishedRoots, RewritesAccumulatorWithoutChangingFrontierOrCode)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    Value code(Value::from_oop(context.compile_file(L"pass\n")));
    TValue<Float> original(thread.make_object_value<Float>(1));
    TValue<Float> replacement(thread.make_object_value<Float>(2));
    PublishedFrameState record =
        PublishedFrameState::idle(thread.clover_frame_sentinel());
    record.accumulator_or_not_present = original.raw_value();
    record.active_code_object_or_not_present = code;
    thread.publish_safepoint(record);

    rewrite_published(thread, original.extract(), replacement.extract());
    EXPECT_EQ(replacement.raw_value(),
              thread.published_frame().accumulator_or_not_present);
    EXPECT_EQ(code, thread.published_frame().active_code_object_or_not_present);
    auto roots = cl::test::collect_thread_roots(thread);
    EXPECT_TRUE(roots.contains(replacement.extract()));
    EXPECT_TRUE(roots.contains(code.get_ptr<CodeObject>()));
    EXPECT_FALSE(roots.contains(original.extract()));

    for(Value immediate:
        {Value::not_present(), Value::None(), Value::from_smi(42)})
    {
        PublishedFrameState immediate_record =
            PublishedFrameState::idle(thread.clover_frame_sentinel());
        immediate_record.accumulator_or_not_present = immediate;
        thread.publish_safepoint(immediate_record);
        thread.visit_published_root_slots([](HeapReferenceSlot slot) {
            EXPECT_EQ(nullptr, slot.load_pointer());
        });
        EXPECT_EQ(immediate,
                  thread.published_frame().accumulator_or_not_present);
    }
}

TEST(PublishedRoots, InterpreterResumesWithRewrittenAccumulator)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    StackRoot<TValue<CodeObject>> replacement(
        &thread, test::make_stable_test_code(thread));
    CodeObject *code =
        context.compile_file(L"def value():\n    return 37.25\nvalue()\n");
    AccumulatorRewrite state{replacement.extract()};
    context.vm().set_safepoint_callback_for_testing(rewrite_at_safepoint,
                                                    &state);
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = thread.run_clovervm_code_object(code);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);

    EXPECT_TRUE(state.rewrote);
    EXPECT_EQ(replacement.raw_value(), result);
}
