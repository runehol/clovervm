#include "builtin_types/float.h"
#include "bytecode/code_object_builder.h"
#include "memory/managed_frame_roots.h"
#include "runtime/exception_handling.h"
#include "runtime/native_stack.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

using namespace cl;

TEST(NativeStack, ResolvesFrameKindsWithVm)
{
    test::VmTestContext context;
    const VirtualMachine *vm = &context.vm();
    EXPECT_EQ(FrameKind::Interpreter,
              classify_frame(vm, &cl_interpreter_resume));
    EXPECT_EQ(FrameKind::Native, classify_frame(vm, &cl_recursive_return));
#if defined(__aarch64__)
    EXPECT_EQ(FrameKind::InterpreterToJit,
              classify_frame(vm, &cl_resume_interpreter_from_jit));
    EXPECT_EQ(FrameKind::JitToInterpreter,
              classify_frame(vm, &cl_resume_jit_from_interpreter));
    EXPECT_EQ(FrameKind::JitToInterpreter,
              classify_frame(vm, &cl_resume_jit_from_side_exit));
#endif
}

TEST(NativeStack, ReferenceMapRewritesOnlySelectedCells)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    TValue<Float> original(thread.make_object_value<Float>(1));
    TValue<Float> replacement(thread.make_object_value<Float>(2));
    Value stack[100];
    Value *fp = stack + 96;
    auto &save = thread.transition_execution_context();
    auto words = save.register_file();
    const uint32_t bitmap[] = {1u | (1u << 31), 1u, 0, 1u};
    constexpr size_t last_gpr =
        jit::TransitionExecutionContext::GprSlotCount - 1;
    constexpr uint32_t mask = 1u | (1u << last_gpr);

    for(bool stack_roots: {false, true})
    {
        for(bool register_roots: {false, true})
        {
            std::ranges::fill(stack, original.raw_value());
            std::ranges::fill(words,
                              std::bit_cast<uint64_t>(original.raw_value()));
            ReferenceMapView map{3, register_roots ? mask : 0, {}};
            if(stack_roots)
                map.stack_bitmap = bitmap;
            unsigned visited = 0;
            visit_reference_map_root_slots(
                map, fp, save.saved_gprs(), [&](HeapReferenceSlot slot) {
                    ++visited;
                    EXPECT_EQ(original.extract(), slot.load_pointer());
                    slot.rewrite_pointer(replacement.extract());
                });
            EXPECT_EQ(visited,
                      (stack_roots ? 4u : 0u) + (register_roots ? 2u : 0u));
            for(int i = -96; i <= 3; ++i)
            {
                bool selected =
                    stack_roots && (i == 3 || i == -28 || i == -29 || i == -93);
                EXPECT_EQ(fp[i], selected ? replacement.raw_value()
                                          : original.raw_value());
            }
            for(size_t i = 0; i < words.size(); ++i)
            {
                bool selected = register_roots && (i == 0 || i == last_gpr);
                EXPECT_EQ(words[i], std::bit_cast<uint64_t>(
                                        selected ? replacement.raw_value()
                                                 : original.raw_value()));
            }
        }
    }
}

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
                         reinterpret_cast<uintptr_t>(stack)};
    unsigned visited = 0;
    visit_native_stack_root_slots(thread, walk, [&](HeapReferenceSlot slot) {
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

TEST(NativeStack, AssociatesEachReturnPcWithItsCaller)
{
    alignas(FrameAlignmentBytes) Value stack[12]{};
    Value *inner = stack + 2;
    Value *middle = stack + 6;
    Value *outer = stack + 10;
    inner[0] = encode_frame_payload_ptr(middle);
    inner[1] = encode_frame_payload_ptr(&cl_recursive_return);
    middle[0] = encode_frame_payload_ptr(outer);
    middle[1] = encode_frame_payload_ptr(&cl_interpreter_resume);
    outer[0] = encode_frame_payload_ptr(std::end(stack));
    outer[1] = encode_frame_payload_ptr(&cl_outermost_return);

    NativeStackWalk walk{inner, &cl_interpreter_marker,
                         reinterpret_cast<uintptr_t>(stack)};
    const char *sites[] = {&cl_interpreter_marker, &cl_recursive_return,
                           &cl_interpreter_resume};
    size_t count = 0;
    walk.visit_frames(
        [&](Value *fp, const char *site, const Value *lower, Value *previous) {
            ASSERT_LT(count, std::size(sites));
            EXPECT_EQ(inner + 4 * count, fp);
            EXPECT_EQ(sites[count], site);
            EXPECT_EQ(fp == middle ? StaticFrameKind::NativeOrJit
                                   : StaticFrameKind::Interpreter,
                      classify_frame(site));
            EXPECT_EQ(fp - 2, lower);
            EXPECT_EQ(fp == outer ? std::end(stack) : fp + 4, previous);
            ++count;
        });
    EXPECT_EQ(count, 3u);
}

TEST(NativeStackDeathTest, RejectsBrokenLinks)
{
    alignas(FrameAlignmentBytes) Value record[4];
    record[1] = encode_frame_payload_ptr(&cl_recursive_return);
    NativeStackWalk walk{record, &cl_recursive_return,
                         reinterpret_cast<uintptr_t>(record)};
    auto visit = [](Value *, const char *, const Value *, const Value *) {};
    record[0] = encode_frame_payload_ptr(record);
    EXPECT_DEATH(walk.visit_frames(visit), "");
    // A readable, terminating record that fails only the alignment check.
    NativeFrameRecord terminal{std::end(record), &cl_outermost_return};
    auto *misaligned = reinterpret_cast<std::byte *>(record) + 1;
    std::memcpy(misaligned, &terminal, sizeof(terminal));
    walk.fp = reinterpret_cast<Value *>(misaligned);
    EXPECT_DEATH(walk.visit_frames(visit), "");
}

TEST(NativeStack, CountsOnlyCallsDiscardedBeforeTheCatchingFrame)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(L"pass\n");
    ASSERT_GE(code->code.size(), 3u);
    const uint8_t *base = code->code.data();
    code->exception_table = {{0, 1, 2}};

    // Model recursive calls. Only the outermost call is protected. Its
    // saved continuation is immediately past the protected range.
    constexpr size_t depth = 511;
    alignas(FrameAlignmentBytes) Value frames[depth + 1][FrameHeaderSize]{};
    Value *outer = frames[depth] + FrameBelowFpSlots;
    for(size_t i = 0; i <= depth; ++i)
    {
        Value *fp = frames[depth - i] + FrameBelowFpSlots;
        fp[FrameHeaderCodeObjectOffset] = Value::from_oop(code);
        fp[FrameHeaderSavedPcOffset] =
            encode_frame_payload_ptr(base + (i == 0 ? 1 : 2));
        if(i != 0)
            fp[FrameHeaderPreviousFpOffset] = encode_frame_payload_ptr(
                frames[depth - i + 1] + FrameBelowFpSlots);
        fp[FrameHeaderCompiledReturnPcOffset] =
            encode_frame_payload_ptr(&cl_interpreter_resume);
        ExceptionalTarget target = resolve_exception_from_interpreter(
            &context.vm(), fp, i == 0 ? base : base + 1, code);
        ASSERT_EQ(target.discarded_frames, i);
        ASSERT_EQ(target.fp, outer);
        ASSERT_EQ(target.interpreted_pc, base + 2);
    }
}

TEST(NativeStack, AdapterExceptionStartsAtItsOwnMachineRecord)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObject *code = context.compile_file(L"pass\n");
    ASSERT_GE(code->code.size(), 3u);
    code->exception_table = {{0, 1, 2}};
    const uint8_t *base = code->code.data();
    alignas(FrameAlignmentBytes) Value frame[FrameHeaderSize]{};
    Value *caller = frame + FrameBelowFpSlots;
    caller[FrameHeaderCodeObjectOffset] = Value::from_oop(code);
    caller[FrameHeaderSavedPcOffset] = encode_frame_payload_ptr(base + 1);

    alignas(FrameAlignmentBytes)
        Value adapter[] = {encode_frame_payload_ptr(caller),
                           encode_frame_payload_ptr(&cl_interpreter_resume)};
    ExceptionalTarget target =
        resolve_exception_from_adapter(&context.vm(), adapter);
    EXPECT_EQ(caller, target.fp);
    EXPECT_EQ(code, target.code_object);
    EXPECT_EQ(base + 2, target.interpreted_pc);
    EXPECT_EQ(1u, target.discarded_frames);
}

TEST(NativeStack, PublishesOnlyWhileServicingManagedEntries)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    struct Observation
    {
        ThreadState *thread;
        bool expect_walk;
        unsigned calls;
    } observation{thread, false, 0};

    context.vm().set_safepoint_trace_observer_for_testing(
        [](void *opaque, const gc::CloverHeapAdapter &) {
            auto &state = *static_cast<Observation *>(opaque);
            ++state.calls;
            EXPECT_EQ(ThreadState::get_active_or_null(), nullptr);
            const NativeStackWalk *walk = state.thread->published_walk();
            ASSERT_EQ(walk != nullptr, state.expect_walk);
            if(!walk)
                return;

            ASSERT_NE(walk->pc, nullptr);
            uintptr_t target = reinterpret_cast<uintptr_t>(walk->fp);
            ASSERT_LE(walk->low, target);
            // The published FP must still be on the live collector chain.
            uintptr_t fp =
                reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
            while(fp < target)
            {
                uintptr_t previous;
                std::memcpy(&previous, reinterpret_cast<void *>(fp),
                            sizeof(previous));
                ASSERT_GT(previous, fp);
                fp = previous;
            }
            EXPECT_EQ(fp, target);
        },
        &observation);

    context.vm().request_collection(CollectionKind::Full);
    thread->poll_safepoint();
    EXPECT_EQ(observation.calls, 1u);
    EXPECT_EQ(thread->published_walk(), nullptr);

    observation.expect_walk = true;
    CodeObject *code = context.compile_file(L"pass\n");
    context.vm().request_collection(CollectionKind::Full);
    EXPECT_FALSE(thread->run_clovervm_code_object(code).is_exception_marker());
    EXPECT_EQ(observation.calls, 2u);
    EXPECT_EQ(thread->published_walk(), nullptr);
    context.vm().set_safepoint_trace_observer_for_testing(nullptr, nullptr);
}
