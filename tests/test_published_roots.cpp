#include "builtin_types/float.h"
#include "bytecode/code_object_builder.h"
#include "memory/heap_reclamation.h"
#include "memory/managed_frame_roots.h"
#include "memory/scoped_root.h"
#include "native_handle_test_helpers.h"
#include "object_model/owned.h"
#include "test_helpers.h"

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
        Float *replacement;
        bool rewrote = false;
    };

    void rewrite_at_safepoint(void *opaque, ThreadState *thread, Value,
                              Value *fp, CodeObject *code, uint32_t pc_offset,
                              const SafepointScanRecord &record)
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
        int32_t original_refs = original->refcount();
        int32_t replacement_refs = state.replacement->refcount();
        size_t zct_size = thread->zero_count_table_size();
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
        EXPECT_EQ(original_refs, original->refcount());
        EXPECT_EQ(replacement_refs, state.replacement->refcount());
        EXPECT_EQ(zct_size, thread->zero_count_table_size());
        state.rewrote = true;
    }
}  // namespace

TEST(PublishedRoots, IdlePublicationStartsAtSentinel)
{
    test::VmTestContext context;
    ThreadState &thread = *context.vm().make_new_thread();
    Value *sentinel = thread.clover_frame_sentinel();
    const SafepointScanRecord &record = thread.safepoint_scan_record();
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
    thread.link_native_entry_frame(fp);
    layout->clear_interpreter_parameter_padding(fp);
    fp[-2] = Value::not_present();
    Owned<TValue<Float>> original(thread.make_object_value<Float>(1));
    Owned<TValue<Float>> replacement(thread.make_object_value<Float>(2));
    Value &parameter = fp[layout->encode_reg(0)];
    parameter = original.raw_value();
    fp[-1] = original.raw_value();

    size_t visited = 0;
    size_t rewritten = 0;
    visit_managed_frame_root_slots(
        thread, SafepointScanRecord::native_frame(fp, *layout),
        [&](HeapReferenceSlot slot) {
            ++visited;
            if(slot.load_pointer() == original.extract())
            {
                slot.rewrite_pointer(replacement.extract());
                ++rewritten;
            }
        });

    EXPECT_EQ(3u, visited);  // Parameter, temporary, and caller code.
    EXPECT_EQ(2u, rewritten);
    EXPECT_EQ(replacement.raw_value(), parameter);
    EXPECT_EQ(replacement.raw_value(), fp[-1]);
    EXPECT_EQ(Value::not_present(), fp[-2]);
    EXPECT_EQ(Value::not_present(), fp[FrameHeaderSize]);
    EXPECT_EQ(
        thread.clover_frame_sentinel(),
        decode_frame_payload_ptr<Value *>(fp[FrameHeaderPreviousFpOffset]));
}

TEST(PublishedRoots, RewritesAccumulatorWithoutChangingFrontierOrCode)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    Owned<TValue<Float>> original(thread.make_object_value<Float>(1));
    Owned<TValue<Float>> replacement(thread.make_object_value<Float>(2));
    Owned<Value> code(Value::from_oop(context.compile_file(L"pass\n")));
    SafepointScanRecord record =
        SafepointScanRecord::idle(thread.clover_frame_sentinel());
    record.accumulator_or_not_present = original.raw_value();
    record.active_code_object_or_not_present = code.value();
    thread.publish_safepoint_scan_record(record);

    rewrite_published(thread, original.extract(), replacement.extract());
    EXPECT_EQ(replacement.raw_value(),
              thread.safepoint_scan_record().accumulator_or_not_present);
    EXPECT_EQ(code.value(),
              thread.safepoint_scan_record().active_code_object_or_not_present);
    ReclamationRootSet roots;
    collect_reclamation_roots_from_thread(roots, thread);
    EXPECT_TRUE(roots.contains(replacement.extract()));
    EXPECT_TRUE(roots.contains(code.value().get_ptr<CodeObject>()));
    EXPECT_FALSE(roots.contains(original.extract()));

    for(Value immediate:
        {Value::not_present(), Value::None(), Value::from_smi(42)})
    {
        SafepointScanRecord immediate_record =
            SafepointScanRecord::idle(thread.clover_frame_sentinel());
        immediate_record.accumulator_or_not_present = immediate;
        thread.publish_safepoint_scan_record(immediate_record);
        thread.visit_published_root_slots([](HeapReferenceSlot slot) {
            EXPECT_EQ(nullptr, slot.load_pointer());
        });
        EXPECT_EQ(immediate,
                  thread.safepoint_scan_record().accumulator_or_not_present);
    }
}

TEST(PublishedRoots, NestedNativeReentryRestoresRewrittenSavedCells)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    Owned<TValue<Float>> outer(thread.make_object_value<Float>(1));
    Owned<TValue<Float>> inner(thread.make_object_value<Float>(2));
    Owned<TValue<Float>> replacement(thread.make_object_value<Float>(3));
    Owned<Value> code(Value::from_oop(context.compile_file(L"pass\n")));
    Owned<Value> inner_code(Value::from_oop(context.compile_file(L"pass\n")));
    Value *frontier = thread.clover_frame_frontier();
    CodeObject *published_code = code.value().get_ptr<CodeObject>();
    SafepointScanRecord outer_record =
        SafepointScanRecord::idle(thread.clover_frame_sentinel());
    outer_record.active_code_object_or_not_present = code.value();
    outer_record.accumulator_or_not_present = outer.raw_value();
    thread.publish_safepoint_scan_record(outer_record);
    thread.visit_published_root_slots([&](HeapReferenceSlot slot) {
        HeapObject *object = slot.load_pointer();
        EXPECT_TRUE(object == outer.extract() || object == published_code);
    });
    int32_t outer_refs = outer.extract()->refcount();
    int32_t inner_refs = inner.extract()->refcount();
    int32_t replacement_refs = replacement.extract()->refcount();
    size_t zct_size = thread.zero_count_table_size();
    {
        test::NativeHandleRootRegion outer_region(&thread);
        Value *outer_frontier = thread.clover_frame_frontier();
        EXPECT_EQ(outer_frontier, thread.safepoint_scan_record().frame_low());
        SafepointScanRecord inner_record =
            SafepointScanRecord::idle(thread.clover_frame_sentinel());
        inner_record.active_code_object_or_not_present = inner_code.value();
        inner_record.accumulator_or_not_present = inner.raw_value();
        thread.publish_safepoint_scan_record(inner_record);
        {
            test::NativeHandleRootRegion inner_region(&thread);
            // Reentry replaces the current record entirely. Only the scoped
            // saved cells can keep the suspended publications visible here.
            thread.publish_safepoint_scan_record(
                SafepointScanRecord::idle(thread.clover_frame_sentinel()));
            EXPECT_EQ(thread.clover_frame_sentinel(),
                      thread.safepoint_scan_record().frame_pointer);
            EXPECT_EQ(nullptr, thread.safepoint_scan_record().resume_pc);
            ReclamationRootSet roots;
            collect_reclamation_roots_from_thread(roots, thread);
            EXPECT_TRUE(roots.contains(outer.extract()));
            EXPECT_TRUE(roots.contains(inner.extract()));
            EXPECT_TRUE(roots.contains(code.value().get_ptr<CodeObject>()));
            EXPECT_TRUE(
                roots.contains(inner_code.value().get_ptr<CodeObject>()));
            thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
                HeapObject *object = slot.load_pointer();
                if(object == outer.extract() || object == inner.extract())
                {
                    slot.rewrite_pointer(replacement.extract());
                }
            });
        }
        EXPECT_EQ(replacement.raw_value(),
                  thread.safepoint_scan_record().accumulator_or_not_present);
        EXPECT_EQ(
            inner_code.value(),
            thread.safepoint_scan_record().active_code_object_or_not_present);
        EXPECT_EQ(outer_frontier, thread.clover_frame_frontier());
        EXPECT_EQ(thread.clover_frame_sentinel(),
                  thread.safepoint_scan_record().frame_pointer);
        EXPECT_EQ(nullptr, thread.safepoint_scan_record().resume_pc);
    }
    EXPECT_EQ(replacement.raw_value(),
              thread.safepoint_scan_record().accumulator_or_not_present);
    EXPECT_EQ(code.value(),
              thread.safepoint_scan_record().active_code_object_or_not_present);
    EXPECT_EQ(frontier, thread.clover_frame_frontier());
    EXPECT_EQ(thread.clover_frame_sentinel(),
              thread.safepoint_scan_record().frame_pointer);
    EXPECT_EQ(nullptr, thread.safepoint_scan_record().resume_pc);
    EXPECT_EQ(outer_refs, outer.extract()->refcount());
    EXPECT_EQ(inner_refs, inner.extract()->refcount());
    EXPECT_EQ(replacement_refs, replacement.extract()->refcount());
    EXPECT_EQ(zct_size, thread.zero_count_table_size());
    thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
        EXPECT_NE(replacement.extract(), slot.load_pointer());
    });
    thread.publish_safepoint_scan_record(
        SafepointScanRecord::idle(thread.clover_frame_sentinel()));
    EXPECT_EQ(thread.clover_frame_sentinel(),
              thread.safepoint_scan_record().frame_pointer);
    EXPECT_EQ(nullptr, thread.safepoint_scan_record().resume_pc);
}

TEST(PublishedRoots, InterpreterResumesWithRewrittenAccumulator)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    Owned<TValue<Float>> replacement(thread.make_object_value<Float>(83.5));
    CodeObject *code =
        context.compile_file(L"def value():\n    return 37.25\nvalue()\n");
    AccumulatorRewrite state{replacement.extract()};
    context.vm().set_safepoint_callback_for_testing(rewrite_at_safepoint,
                                                    &state);
    context.vm().set_fire_every_safepoint_for_testing(true);
    context.vm().request_safepoint();
    Value result = thread.run_clovervm_code_object(code);
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);

    EXPECT_TRUE(state.rewrote);
    EXPECT_EQ(replacement.raw_value(), result);
}
