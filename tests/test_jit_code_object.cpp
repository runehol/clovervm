#include "builtin_types/str.h"
#include "bytecode/code_object.h"
#include "gc/clover_heap_adapter.h"
#include "gc_test_helpers.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/code_cache.h"
#include "jit/code_cache_slab.h"
#include "jit/jit_code_object.h"
#include "jit/jit_compiler.h"
#include "jit/jit_config.h"
#include "memory/managed_frame_roots.h"
#include "memory/native_layout_descriptor.h"
#include "memory/root.h"
#include "runtime/exception_handling.h"
#include "runtime/fatal.h"
#include "runtime/machine_address_internal.h"
#include "runtime/native_stack.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <utility>

namespace cl::jit
{
    namespace
    {
        Value PRESERVE_NONE unused_interpreter_entry(Value, Value *,
                                                     const uint8_t *, void *,
                                                     CodeObject *,
                                                     ThreadState *)
        {
            fatal("JIT code object tests do not execute their fixture code");
        }

        MachineAddress test_interpreter_tail_entry_thunk()
        {
            return cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&unused_interpreter_entry));
        }

        PublishedCode publish_test_code(CodeCache &cache, Value pool_value)
        {
            constexpr size_t code_size = 3 * sizeof(uint32_t);
            Result<CodeAllocationProposal, JitCodeError> proposal_result =
                cache.propose(code_size, sizeof(Value), alignof(Value));
            EXPECT_TRUE(proposal_result);
            CodeAllocationProposal proposal =
                std::move(proposal_result).value();

            Result<CodeAllocation, JitCodeError> allocation_result =
                proposal.commit(code_size);
            EXPECT_TRUE(allocation_result);
            CodeAllocation allocation = std::move(allocation_result).value();
            std::ranges::fill(allocation.writable_code().first(code_size),
                              std::byte{0});
            *reinterpret_cast<Value *>(allocation.constant_pool().data()) =
                pool_value;

            ReferenceMapTableBuilder maps;
            EXPECT_TRUE(maps.add(allocation.code.execute_address(),
                                 std::array{4, -1}, 1u << 2));
            EXPECT_TRUE(
                maps.add(allocation.code.execute_address().offset_by(8), {}));
            EXPECT_TRUE(cache.publish(allocation));
            return PublishedCode(allocation.code, allocation.constant_pool(),
                                 allocation.constant_pool_address(), 1,
                                 allocation.encoded_code_size(),
                                 FrameLayout(1, 3, 5), maps.finalize());
        }

        JitCodeObject *make_test_code(ThreadState *thread)
        {
            PublishedCode published =
                publish_test_code(thread->code_cache(), Value::None());
            return thread->make_internal_raw<JitCodeObject>(
                thread->get_machine(), nullptr, published.code(),
                test_interpreter_tail_entry_thunk(), published.constant_pool(),
                published.tagged_value_count(), published.encoded_code_size(),
                published.frame_layout(), published.take_reference_maps());
        }
    }  // namespace

    TEST(JitCodeObject, NativeDestructionLeavesCodeCacheStorageIntact)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<String> child(thread->make_object_value<String>(L"pool"));
        PublishedCode published =
            publish_test_code(thread->code_cache(), child.raw_value());
        const MachineAddress entry = published.entry();
        VirtualMachine &vm = context.vm();
        EXPECT_EQ(nullptr, vm.lookup_jit_code_object(
                               test_interpreter_tail_entry_thunk()));
        EXPECT_EQ(nullptr, vm.lookup_jit_code_object(entry));

        alignas(JitCodeObject) std::byte storage[sizeof(JitCodeObject)];
        JitCodeObject *jit_code = new(storage) JitCodeObject(
            &vm, nullptr, published.code(), test_interpreter_tail_entry_thunk(),
            published.constant_pool(), published.tagged_value_count(),
            published.encoded_code_size(), published.frame_layout(),
            published.take_reference_maps());

        EXPECT_EQ(jit_code, vm.lookup_jit_code_object(entry));
        const size_t size = published.encoded_code_size();
        EXPECT_EQ(jit_code,
                  vm.lookup_jit_code_object(entry.offset_by(size - 1)));
        EXPECT_EQ(nullptr, vm.lookup_jit_code_object(entry.offset_by(size)));
        EXPECT_EQ(nullptr, vm.lookup_jit_code_object(
                               entry.offset_by(published.code().capacity())));
        EXPECT_EQ(nullptr,
                  vm.lookup_jit_code_object(published.constant_pool_address()));

        const auto &descriptor =
            native_layout_descriptor_for(JitCodeObject::native_layout);
        ASSERT_EQ(JitCodeObject::destroy, descriptor.destroy);
        EXPECT_EQ((ReferenceMapLookup{jit_code->reference_maps().lookup(entry),
                                      jit_code}),
                  vm.lookup_reference_map(entry));
        descriptor.destroy(&vm, jit_code);
        EXPECT_EQ(ReferenceMapLookup{}, vm.lookup_reference_map(entry));
        EXPECT_EQ(nullptr, vm.lookup_jit_code_object(entry));
        EXPECT_EQ(child.raw_value(), published.tagged_values()[0]);
    }

    TEST(JitCodeObject, SlabIndexAllowsCollectionInEitherOrder)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);

        for(int survivor: {0, 1})
        {
            JitCodeObject *objects[] = {make_test_code(thread),
                                        make_test_code(thread)};
            const MachineAddress live = objects[survivor]->entry();
            const MachineAddress dead = objects[1 - survivor]->entry();
            CodeCacheSlab *slab = context.vm().lookup_code_cache_slab(live);
            ASSERT_NE(nullptr, slab);
            ASSERT_EQ(slab, context.vm().lookup_code_cache_slab(dead));
            EXPECT_EQ(objects[1 - survivor],
                      slab->lookup_jit_code_object(dead));
            {
                StackHeapRoot<JitCodeObject> root(thread, objects[survivor]);
                ASSERT_TRUE(context.collect_at_safepoint());
                EXPECT_EQ(nullptr, slab->lookup_jit_code_object(dead));
                EXPECT_EQ(ReferenceMapLookup{},
                          context.vm().lookup_reference_map_uncached(dead));
                EXPECT_EQ(ReferenceMapLookup{},
                          context.vm().lookup_reference_map(dead));
                EXPECT_EQ(root.get(), slab->lookup_jit_code_object(live));
                EXPECT_EQ((ReferenceMapLookup{
                              root->reference_maps().lookup(live), root.get()}),
                          context.vm().lookup_reference_map(live));
            }
            ASSERT_TRUE(context.collect_at_safepoint());
            EXPECT_EQ(nullptr, slab->lookup_jit_code_object(live));
            EXPECT_EQ(ReferenceMapLookup{},
                      context.vm().lookup_reference_map(live));
        }
    }

    TEST(JitCodeObject, StackHeapRootKeepsUnpublishedCodeAndConstantsAlive)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        auto child = thread->make_object_value<String>(L"pool");
        auto published =
            publish_test_code(thread->code_cache(), child.raw_value());
        StackHeapRoot<JitCodeObject> root(
            thread,
            thread->make_internal_raw<JitCodeObject>(
                thread->get_machine(), nullptr, published.code(),
                test_interpreter_tail_entry_thunk(), published.constant_pool(),
                published.tagged_value_count(), published.encoded_code_size(),
                published.frame_layout(), published.take_reference_maps()));
        ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
            EXPECT_TRUE(marks.is_marked(root.get()));
            HeapObject *constant = test::trace_survivor(marks, child.extract());
            ASSERT_NE(nullptr, constant);
            ASSERT_EQ(1u, root->tagged_values().size());
            EXPECT_EQ(constant, root->tagged_values()[0].as.ptr);
        }));
    }

    TEST(JitCodeObject, OwnsReferenceMapsAcrossCollection)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        PublishedCode published =
            publish_test_code(thread->code_cache(), Value::None());
        const VirtualMachine &vm = context.vm();
        const MachineAddress pc = published.entry();
        const uint32_t *header = published.reference_maps().lookup(pc);
        ASSERT_NE(nullptr, header);
        StackHeapRoot<JitCodeObject> root(
            thread,
            thread->make_internal_raw<JitCodeObject>(
                thread->get_machine(), nullptr, published.code(),
                test_interpreter_tail_entry_thunk(), published.constant_pool(),
                published.tagged_value_count(), published.encoded_code_size(),
                published.frame_layout(), published.take_reference_maps()));
        ASSERT_TRUE(context.collect_at_safepoint());
        const ReferenceMapLookup expected{header, root.get()};
        ASSERT_EQ(expected, vm.lookup_reference_map_uncached(pc));
        EXPECT_EQ(expected, vm.lookup_reference_map(pc));
        EXPECT_EQ(ReferenceMapLookup{},
                  vm.lookup_reference_map(pc.offset_by(4)));
        EXPECT_EQ(ReferenceMapLookup{},
                  vm.lookup_reference_map(test_interpreter_tail_entry_thunk()));
        EXPECT_EQ(root.get(), vm.lookup_jit_code_object(pc.offset_by(4)));
        EXPECT_EQ(ReferenceMapLookup{},
                  vm.lookup_reference_map_uncached(pc.offset_by(4)));
        const ReferenceMapLookup empty =
            vm.lookup_reference_map_uncached(pc.offset_by(8));
        ASSERT_NE(nullptr, empty.map);
        EXPECT_EQ(root.get(), empty.owner);
        EXPECT_EQ(empty, vm.lookup_reference_map(pc.offset_by(8)));
        EXPECT_EQ(0u, *empty.map);
        EXPECT_EQ(ReferenceMapLookup{},
                  vm.lookup_reference_map_uncached(
                      pc.offset_by(published.encoded_code_size())));
        EXPECT_EQ(ReferenceMapLookup{}, vm.lookup_reference_map_uncached(
                                            published.constant_pool_address()));
        EXPECT_EQ(ReferenceMapLookup{},
                  vm.lookup_reference_map_uncached(
                      test_interpreter_tail_entry_thunk()));
        const ReferenceMapView map = decode_reference_map(header);
        EXPECT_EQ(4, map.highest_slot);
        EXPECT_EQ(1u << 2, map.register_mask);
        ASSERT_EQ(1u, map.stack_bitmap.size());
        EXPECT_EQ(0x21u, map.stack_bitmap[0]);
    }

#if defined(__aarch64__)
    TEST(JitCodeObject, ExceptionSearchCountsCompiledCallsAndAdapters)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        CodeObject *code = context.compile_file(L"pass\n");
        ASSERT_GE(code->code.size(), 3u);
        code->exception_table = {{0, 1, 2}};
        const uint8_t *base = code->code.data();
        JitCodeObject *compiled = make_test_code(thread);
        const char *resume = reinterpret_cast<const char *>(
            compiled->entry().offset_by(8).bits());

        // An interpreted handler surrounds two compiled activations.
        // The innermost interpreter was called or recovered by a side exit.
        for(const char *bridge:
            {&cl_resume_jit_from_interpreter, &cl_resume_jit_from_side_exit})
        {
            const char *returns[] = {bridge, resume, resume,
                                     &cl_resume_interpreter_from_jit,
                                     &cl_interpreter_resume};
            alignas(FrameAlignmentBytes) Value frames[6][FrameHeaderSize]{};
            for(size_t i = 0; i < std::size(returns); ++i)
            {
                Value *fp = frames[i] + FrameBelowFpSlots;
                fp[FrameHeaderPreviousFpOffset] =
                    encode_frame_payload_ptr(frames[i + 1] + FrameBelowFpSlots);
                fp[FrameHeaderCompiledReturnPcOffset] =
                    encode_frame_payload_ptr(returns[i]);
            }
            Value *outer = frames[5] + FrameBelowFpSlots;
            outer[FrameHeaderCodeObjectOffset] = Value::from_oop(code);
            outer[FrameHeaderSavedPcOffset] =
                encode_frame_payload_ptr(base + 1);
            ExceptionalTarget target = resolve_exception_from_interpreter(
                &context.vm(), frames[0] + FrameBelowFpSlots, base + 1, code);
            EXPECT_EQ(outer, target.fp);
            EXPECT_EQ(base + 2, target.interpreted_pc);
            EXPECT_EQ(std::size(returns), target.discarded_frames);

            // Start inside the same chain at the adapter, then at its
            // compiled caller. Both must retain the outer handler's link.
            target = resolve_exception_from_adapter(
                &context.vm(), frames[1] + FrameBelowFpSlots);
            EXPECT_EQ(outer, target.fp);
            EXPECT_EQ(base + 2, target.interpreted_pc);
            EXPECT_EQ(4u, target.discarded_frames);
            target = resolve_exception_from_jit(&context.vm(),
                                                frames[2] + FrameBelowFpSlots,
                                                compiled->entry().offset_by(8));
            EXPECT_EQ(outer, target.fp);
            EXPECT_EQ(base + 2, target.interpreted_pc);
            EXPECT_EQ(3u, target.discarded_frames);
        }
    }
#endif

    TEST(JitCodeObject, StackWalkTracesBothOwnersAcrossAnUnmappedFrame)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        JitCodeObject *inner_code = make_test_code(thread);
        JitCodeObject *outer_code = make_test_code(thread);
        auto original = thread->make_object_value<String>(L"original");
        auto replacement = thread->make_object_value<String>(L"replacement");

        alignas(FrameAlignmentBytes) Value stack[16]{};
        Value *inner = stack + 2;
        Value *native = stack + 8;
        Value *outer = stack + 12;
        inner[0] = encode_frame_payload_ptr(native);
        inner[1] = encode_frame_payload_ptr(&cl_recursive_return);
        native[0] = encode_frame_payload_ptr(outer);
        // The outer continuation has an empty map.
        native[1] = encode_frame_payload_ptr(reinterpret_cast<const char *>(
            outer_code->entry().offset_by(8).bits()));
        outer[0] = encode_frame_payload_ptr(stack + 16);
        outer[1] = encode_frame_payload_ptr(&cl_outermost_return);
        inner[4] = inner[-1] = native[-1] = original.raw_value();
        auto gprs = thread->transition_execution_context().saved_gprs();
        gprs[2] = std::bit_cast<uint64_t>(original.raw_value());

        NativeStackWalk walk{
            inner, reinterpret_cast<const char *>(inner_code->entry().bits()),
            reinterpret_cast<uintptr_t>(stack)};
        unsigned inner_roots = 0;
        unsigned outer_roots = 0;
        visit_native_stack_root_slots(
            *thread, walk, [&](HeapReferenceSlot slot) {
                HeapObject *object = slot.load_pointer();
                if(object == inner_code)
                    ++inner_roots;
                else if(object == outer_code)
                    ++outer_roots;
                else
                {
                    ASSERT_EQ(original.extract(), object);
                    slot.rewrite_pointer(replacement.extract());
                }
            });
        EXPECT_EQ(1u, inner_roots);
        EXPECT_EQ(1u, outer_roots);
        EXPECT_EQ(replacement.raw_value(), inner[4]);
        EXPECT_EQ(replacement.raw_value(), inner[-1]);
        EXPECT_EQ(original.raw_value(), native[-1]);
        EXPECT_EQ(std::bit_cast<uint64_t>(replacement.raw_value()), gprs[2]);
    }

    TEST(ReferenceMapLookup, CacheCanPublishAMapWithoutAnOwner)
    {
        static_assert(sizeof(DirectMappedPcCache<ReferenceMapLookup, 1024>) ==
                      24 * 1024);
        test::VmTestContext context;
        VirtualMachine &vm = context.vm();
        const MachineAddress pc = test_interpreter_tail_entry_thunk();
        ReferenceMapTableBuilder builder;
        ASSERT_TRUE(builder.add(pc, std::array{-1}));
        const ReferenceMapTable table = builder.finalize();
        vm.publish_reference_maps(table, nullptr);
        const ReferenceMapLookup result = vm.lookup_reference_map(pc);
        EXPECT_EQ(table.lookup(pc), result.map);
        EXPECT_EQ(nullptr, result.owner);
        alignas(FrameAlignmentBytes) Value stack[4]{};
        stack[1] = Value::None();
        stack[2] = encode_frame_payload_ptr(stack + 4);
        stack[3] = encode_frame_payload_ptr(&cl_outermost_return);
        NativeStackWalk walk{stack + 2,
                             reinterpret_cast<const char *>(pc.bits()),
                             reinterpret_cast<uintptr_t>(stack)};
        unsigned visited = 0;
        visit_native_stack_root_slots(
            *context.thread(), walk, [&](HeapReferenceSlot slot) {
                EXPECT_EQ(nullptr, slot.load_pointer());
                ++visited;
            });
        EXPECT_EQ(1u, visited);
        vm.unpublish_reference_maps(table, nullptr);
        EXPECT_EQ(ReferenceMapLookup{}, vm.lookup_reference_map(pc));
    }

#if defined(__aarch64__)
    TEST(ReferenceMapLookup, LinkedIntrinsicsMapOnlyBoundArguments)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        const VirtualMachine &vm = context.vm();
        using cl::detail::MachineAddressAccess;
        TValue<String> original =
            thread->make_object_value<String>(L"argument");
        TValue<String> moved = thread->make_object_value<String>(L"moved");
        const char *const labels[]{
#define CL_INTRINSIC_ADAPTER(n) &cl_resume_interpreter_from_intrinsic##n,
#include "runtime/intrinsic_adapter.def"
#undef CL_INTRINSIC_ADAPTER
        };
        for(size_t arity = 0; arity < std::size(labels); ++arity)
        {
            SCOPED_TRACE(arity);
            const MachineAddress pc =
                MachineAddressAccess::from_pointer(labels[arity]);
            EXPECT_EQ(nullptr, vm.lookup_code_cache_slab(pc));
            const ReferenceMapLookup entry = vm.lookup_reference_map(pc);
            ASSERT_NE(nullptr, entry.map);
            EXPECT_EQ(nullptr, entry.owner);
            EXPECT_EQ(entry, vm.lookup_reference_map_uncached(pc));
            EXPECT_EQ(ReferenceMapLookup{},
                      vm.lookup_reference_map_uncached(pc.offset_by(4)));
            EXPECT_EQ(0u, decode_reference_map(entry.map).register_mask);

            // Keep a spare slot even at maximum arity to detect over-scanning.
            alignas(FrameAlignmentBytes) Value frame[FrameAboveFpSlots + 8];
            frame[0] = encode_frame_payload_ptr(std::end(frame));
            frame[1] = encode_frame_payload_ptr(&cl_outermost_return);
            Value *args = frame + FrameAboveFpSlots;
            std::fill(args, std::end(frame), original.raw_value());
            NativeStackWalk walk{frame, labels[arity],
                                 reinterpret_cast<uintptr_t>(frame)};
            visit_native_stack_root_slots(
                *thread, walk, [&](HeapReferenceSlot slot) {
                    ASSERT_EQ(original.extract(), slot.load_pointer());
                    slot.rewrite_pointer(moved.extract());
                });
            for(size_t i = 0; i < 8; ++i)
                EXPECT_EQ(i < arity ? moved.raw_value() : original.raw_value(),
                          args[i]);
        }
        for(const char *label:
            {&cl_native_adapters_begin, &cl_native_adapters_end})
        {
            const MachineAddress address =
                MachineAddressAccess::from_pointer(label);
            EXPECT_EQ(ReferenceMapLookup{},
                      vm.lookup_reference_map_uncached(address));
        }
    }

    TEST(ReferenceMapLookup, AdapterArgumentSurvivesJitCollisionAndSweep)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        VirtualMachine &vm = context.vm();
        const MachineAddress adapter =
            cl::detail::MachineAddressAccess::from_pointer(
                &cl_resume_interpreter_from_intrinsic1);
        const ReferenceMapLookup expected = vm.lookup_reference_map(adapter);
        ASSERT_NE(nullptr, expected.map);

        // Probe the actual cache policy without duplicating the hash or
        // relying on a particular relative placement of text and JIT code.
        DirectMappedPcCache<bool, 1024> probe;
        probe.publish(adapter, true);
        constexpr size_t size = 4096 * sizeof(uint32_t);
        CodeCache &cache = thread->code_cache();
        auto proposal = cache.propose(size, 0, 1);
        ASSERT_TRUE(proposal);
        auto result = proposal.value().commit(size);
        ASSERT_TRUE(result);
        CodeAllocation &allocation = result.value();
        std::ranges::fill(allocation.writable_code().first(size), std::byte{0});
        ASSERT_TRUE(cache.publish(allocation));
        const MachineAddress begin = allocation.code.execute_address();
        MachineAddress pc = begin;
        while(pc < begin.offset_by(size) &&
              !probe.lookup(pc, [](MachineAddress) { return true; }))
            pc = pc.offset_by(sizeof(uint32_t));
        ASSERT_LT(pc, begin.offset_by(size));
        ReferenceMapTableBuilder builder;
        ASSERT_TRUE(builder.add(pc, {}));

        auto check_argument = [&] {
            ASSERT_EQ(expected, vm.lookup_reference_map(adapter));
            TValue<String> original =
                thread->make_object_value<String>(L"argument");
            TValue<String> moved = thread->make_object_value<String>(L"moved");
            alignas(FrameAlignmentBytes)
                Value frame[4]{encode_frame_payload_ptr(frame + 4),
                               encode_frame_payload_ptr(&cl_outermost_return),
                               original.raw_value(), original.raw_value()};
            NativeStackWalk walk{frame, &cl_resume_interpreter_from_intrinsic1,
                                 reinterpret_cast<uintptr_t>(frame)};
            visit_native_stack_root_slots(
                *thread, walk, [&](HeapReferenceSlot slot) {
                    ASSERT_EQ(original.extract(), slot.load_pointer());
                    slot.rewrite_pointer(moved.extract());
                });
            EXPECT_EQ(moved.raw_value(), frame[2]);
            EXPECT_EQ(original.raw_value(), frame[3]);
        };
        {
            StackHeapRoot<JitCodeObject> root(
                thread, thread->make_internal_raw<JitCodeObject>(
                            &vm, nullptr, allocation.code,
                            test_interpreter_tail_entry_thunk(),
                            allocation.constant_pool(), 0, size,
                            FrameLayout(0, 0, 0), builder.finalize()));
            ASSERT_EQ(root.get(), vm.lookup_reference_map(pc).owner);
            check_argument();
        }
        ASSERT_TRUE(context.collect_at_safepoint());
        ASSERT_EQ(ReferenceMapLookup{}, vm.lookup_reference_map(pc));
        check_argument();
    }
#endif

    TEST(JitCodeObject, CachedLookupMatchesUncachedThroughCollisionsAndSweep)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        VirtualMachine &vm = context.vm();
        CodeCache &cache = thread->code_cache();

        // More exact PCs than buckets guarantees collisions at any slab base.
        constexpr size_t count = 1025;
        constexpr size_t size = count * sizeof(uint32_t);
        auto proposal = cache.propose(size, 0, 1);
        ASSERT_TRUE(proposal);
        auto result = proposal.value().commit(size);
        ASSERT_TRUE(result);
        CodeAllocation &allocation = result.value();
        std::ranges::fill(allocation.writable_code().first(size), std::byte{0});
        ASSERT_TRUE(cache.publish(allocation));
        const MachineAddress begin = allocation.code.execute_address();
        ReferenceMapTableBuilder builder;
        for(size_t i = 0; i < count; ++i)
            ASSERT_TRUE(builder.add(begin.offset_by(i * sizeof(uint32_t)), {}));

        {
            StackHeapRoot<JitCodeObject> root(
                thread, thread->make_internal_raw<JitCodeObject>(
                            &vm, nullptr, allocation.code,
                            test_interpreter_tail_entry_thunk(),
                            allocation.constant_pool(), 0, size,
                            FrameLayout(0, 0, 0), builder.finalize()));
            for(const ReferenceMapEntry &entry:
                root->reference_maps().entries())
            {
                const ReferenceMapLookup expected{entry.map, root.get()};
                ASSERT_EQ(expected, vm.lookup_reference_map_uncached(entry.pc));
                ASSERT_EQ(expected, vm.lookup_reference_map(entry.pc));
            }
        }
        ASSERT_TRUE(context.collect_at_safepoint());
        for(size_t i = 0; i < count; ++i)
            ASSERT_EQ(
                ReferenceMapLookup{},
                vm.lookup_reference_map(begin.offset_by(i * sizeof(uint32_t))));
    }

    TEST(JitCodeObject, IsPublishedIntoCodeObjectSeparately)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation_scope(thread);
        CodeObject *code_object = context.compile_file(L"pass");

        PublishedCode published =
            publish_test_code(thread->code_cache(), Value::None());
        JitCodeObject *jit_code = thread->make_internal_raw<JitCodeObject>(
            thread->get_machine(), code_object, published.code(),
            test_interpreter_tail_entry_thunk(), published.constant_pool(),
            published.tagged_value_count(), published.encoded_code_size(),
            published.frame_layout(), published.take_reference_maps());

        EXPECT_FALSE(code_object->has_jit_code());
#if defined(__aarch64__)
        EXPECT_EQ(select_aarch64_jit_tail_interpreter_entry_thunk(0),
                  code_object->jit_call_entry);
        EXPECT_NE(MachineAddress::null(), code_object->jit_call_entry);
#else
        EXPECT_EQ(MachineAddress::null(), code_object->jit_call_entry);
#endif

        code_object->publish_jit_code(jit_code);

#if defined(__aarch64__)
        EXPECT_EQ(jit_code->entry(), code_object->jit_call_entry);
#else
        EXPECT_EQ(MachineAddress::null(), code_object->jit_call_entry);
#endif

        EXPECT_TRUE(code_object->has_jit_code());
        EXPECT_EQ(jit_code, code_object->get_jit_code());
        const FrameLayout &layout = code_object->get_jit_code()->frame_layout();
        EXPECT_EQ(1u, layout.incoming_slots());
        EXPECT_EQ(3u, layout.spill_slots());
        EXPECT_EQ(5u, layout.outgoing_slots());
        size_t jit_references = 0;
        visit_strong_reference_slots(code_object, [&](HeapReferenceSlot slot) {
            if(slot.load_pointer() == jit_code)
            {
                ++jit_references;
            }
        });
        EXPECT_EQ(1u, jit_references);
    }

    TEST(JitCodeObject, CompiledRootRetainsSourceUntilCycleIsUnreachable)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        // Compile without executing the module so no global binds the function.
        CodeObject *module =
            context.compile_file(L"def identity(x): return x\n");
        CodeObject *source =
            module->constant_table[0].value().get_ptr<CodeObject>();
        auto compiled = compile_jit_code(*thread, *source);
        ASSERT_TRUE(compiled);
        JitCodeObject *jit = compiled.value();
        const MachineAddress entry = jit->entry();
        source->publish_jit_code(jit);

        {
            StackHeapRoot<JitCodeObject> root(thread, jit);
            bool source_alive = false;
            ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
                EXPECT_TRUE(marks.is_marked(root.get()));
                source_alive = marks.is_marked(source);
            }));
            ASSERT_TRUE(source_alive);
            EXPECT_EQ(root.get(), context.vm().lookup_jit_code_object(entry));
        }

        ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
            EXPECT_FALSE(marks.is_marked(jit));
            EXPECT_FALSE(marks.is_marked(source));
        }));
        EXPECT_EQ(nullptr, context.vm().lookup_jit_code_object(entry));
    }

    TEST(JitCodeObject, MinorRepairsPublishedTaggedConstants)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        vm.set_allocation_budget_for_testing(0);
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        StackHeapRoot<CodeObject> code(thread, context.compile_file(L"pass"));
        ASSERT_TRUE(context.collect_at_safepoint());
        ASSERT_EQ(HeapGenerationState::Old, code->generation_state());

        auto child = thread->make_object_value<String>(L"pool");
        ASSERT_EQ(HeapGenerationState::Young,
                  child.extract()->generation_state());
        auto published =
            publish_test_code(thread->code_cache(), child.raw_value());
        auto *jit = thread->make_internal_raw<JitCodeObject>(
            thread->get_machine(), code.get(), published.code(),
            test_interpreter_tail_entry_thunk(), published.constant_pool(),
            published.tagged_value_count(), published.encoded_code_size(),
            published.frame_layout(), published.take_reference_maps());
        code->publish_jit_code(jit);
        // The two code objects are stable. Only the tagged pool points young.
        ASSERT_EQ(HeapGenerationState::Old, code->generation_state());
        ASSERT_EQ(HeapGenerationState::OldRemembered, jit->generation_state());

        auto minors = vm.collection_statistics().minor.count;
        vm.request_collection(CollectionKind::Minor);
        ASSERT_EQ(Value::from_smi(42), context.run_file(L"42\n"));
        ASSERT_EQ(minors + 1, vm.collection_statistics().minor.count);
        ASSERT_EQ(jit, code->get_jit_code());
        EXPECT_EQ(HeapGenerationState::Old, jit->generation_state());
        ASSERT_EQ(1u, jit->tagged_values().size());
        Value repaired = jit->tagged_values()[0];
        ASSERT_NE(child.raw_value(), repaired);
        ASSERT_TRUE(has_native_layout<String>(repaired));
        EXPECT_EQ(HeapGenerationState::Old,
                  repaired.as.ptr->generation_state());
        EXPECT_EQ(L"pool",
                  string_view(TValue<String>::from_value_assumed(repaired)));
        EXPECT_EQ(repaired, published.tagged_values()[0]);
    }

    TEST(JitCodeObject, TieringBudgetTriggersOnlyOnTransitionToZero)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"pass");

        for(uint32_t remaining = InitialJitTieringBudget; remaining > 1;
            --remaining)
        {
            EXPECT_FALSE(code_object->consume_jit_tiering_budget());
        }
        EXPECT_TRUE(code_object->consume_jit_tiering_budget());
        EXPECT_FALSE(code_object->consume_jit_tiering_budget());
    }

    TEST(JitCodeObject, EmptyTaggedPrefixDoesNotVisitPointerLookingPoolData)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        StackRoot<TValue<String>> child(
            thread, thread->make_object_value<String>(L"raw"));
        PublishedCode published =
            publish_test_code(thread->code_cache(), child.raw_value());
        StackHeapRoot<JitCodeObject> jit_code(
            thread,
            thread->make_internal_raw<JitCodeObject>(
                thread->get_machine(), nullptr, published.code(),
                test_interpreter_tail_entry_thunk(), published.constant_pool(),
                0, published.encoded_code_size(), published.frame_layout(),
                published.take_reference_maps()));
        size_t cells = 0;
        visit_strong_reference_slots(jit_code.get(),
                                     [&](HeapReferenceSlot) { ++cells; });
        EXPECT_EQ(0u, cells);
        const int64_t original_bits = child.raw_value().as.integer;
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(original_bits, published.tagged_values()[0].as.integer);
    }

    TEST(JitCodeObject, TracesOnlyTheTaggedPoolPrefix)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation_scope(thread);

        String *string = thread->make_internal_raw<String>(L"tagged");
        StackRoot<Value> retained(thread, Value::from_oop(string));

        Result<CodeAllocationProposal, JitCodeError> proposal_result =
            thread->code_cache().propose(sizeof(uint32_t), 2 * sizeof(Value),
                                         alignof(Value));
        ASSERT_TRUE(proposal_result);
        CodeAllocationProposal proposal = std::move(proposal_result).value();
        Result<CodeAllocation, JitCodeError> allocation_result =
            proposal.commit(sizeof(uint32_t));
        ASSERT_TRUE(allocation_result);
        CodeAllocation allocation = std::move(allocation_result).value();
        auto *pool =
            reinterpret_cast<Value *>(allocation.constant_pool().data());
        pool[0] = retained.value();
        pool[1] = retained.value();
        ASSERT_TRUE(thread->code_cache().publish(allocation));

        StackHeapRoot<JitCodeObject> jit_code(
            thread,
            thread->make_internal_raw<JitCodeObject>(
                thread->get_machine(), nullptr, allocation.code,
                test_interpreter_tail_entry_thunk(), allocation.constant_pool(),
                1, allocation.encoded_code_size(), FrameLayout(0, 0, 0),
                ReferenceMapTable{}));

        TValue<String> replacement(
            thread->make_object_value<String>(L"replacement"));
        size_t cells = 0;
        visit_strong_reference_slots(
            jit_code.get(), [&](HeapReferenceSlot slot) {
                ++cells;
                EXPECT_EQ(string, slot.load_pointer());
                slot.rewrite_pointer(replacement.extract());
            });
        EXPECT_EQ(1u, cells);
        EXPECT_EQ(replacement.raw_value(), pool[0]);
        // The untagged suffix deliberately contains pointer-looking bits.
        EXPECT_EQ(retained.value(), pool[1]);
        visit_strong_reference_slots(
            jit_code.get(),
            [&](HeapReferenceSlot slot) { slot.rewrite_pointer(string); });
        const int64_t original_bits = retained.value().as.integer;
        ASSERT_TRUE(context.collect_at_safepoint());

        EXPECT_EQ(retained.value(), pool[0]);
        EXPECT_EQ(original_bits, pool[1].as.integer);
    }

}  // namespace cl::jit
