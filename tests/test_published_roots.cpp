#include "builtin_types/float.h"
#include "bytecode/code_object_builder.h"
#include "gc_test_helpers.h"
#include "memory/managed_frame_roots.h"
#include "memory/native_root_slots.h"
#include "memory/root.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>

using namespace cl;

namespace
{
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
        visit_native_stack_root_slots(NativeStackWalk::from_native_safepoint(),
                                      rewrite);
        thread->visit_native_root_slots(rewrite);
        state.rewrote = true;
    }
}  // namespace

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
