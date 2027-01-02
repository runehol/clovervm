#include "api/extension_handle.h"
#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/tuple.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "gc/clover_heap_adapter.h"
#include "jit/aarch64_allocation_constraints.h"
#include "jit/aarch64_assembler.h"
#include "jit/aarch64_backend.h"
#include "jit/aarch64_cfg_emitter.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/aarch64_stubs.h"
#include "jit/aarch64_transition.h"
#include "jit/block_order.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/core_bytecode_translator.h"
#include "jit/core_ir_optimization.h"
#include "jit/emission_assignments.h"
#include "jit/graph_builder.h"
#include "jit/graph_rewriter.h"
#include "jit/ir_print.h"
#include "jit/jit_code_object.h"
#include "jit/jit_compiler.h"
#include "jit/jit_config.h"
#include "jit/regalloc/allocator.h"
#include "jit_assignment_test_support.h"
#include "jit_code_cache_test_support.h"
#include "jit_managed_call_test_support.h"
#include "memory/managed_frame_roots.h"
#include "memory/root.h"
#include "object_model/cell.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/overflow_slots.h"
#include "object_model/validity_cell.h"
#include "runtime/exception_object.h"
#include "runtime/machine_address_internal.h"
#include "runtime/native_stack.h"
#include "runtime/runtime_helpers.h"
#include "test_helpers.h"
#include "thread_roots.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using test_support::HandAssignedLocations;

        SideExitRegionId make_single_value_exit(GraphBuilder &builder,
                                                const BytecodeStateOrder &order,
                                                BytecodePCOffset offset)
        {
            auto parameter = builder.make_instruction<ParameterInstruction>();
            std::vector<ProgramValueRef> captured(order.size(),
                                                  ProgramValueRef(parameter));
            auto empty = builder.make_instruction<NotPresentInstruction>();
            captured.resize(order.snapshot_size(), ProgramValueRef(empty));
            auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
                captured, offset);
            return builder
                .make_side_exit_region(std::array{parameter.id()},
                                       std::array{empty.id(), exit.id()})
                ->id();
        }

        constexpr PhysicalRegister x0(RegisterClass::GPR, 0);
        constexpr PhysicalRegister x1(RegisterClass::GPR, 1);
        constexpr PhysicalRegister x2(RegisterClass::GPR, 2);
        constexpr PhysicalRegister x3(RegisterClass::GPR, 3);
        constexpr PhysicalRegister v0(RegisterClass::SIMD, 0);
        constexpr PhysicalRegister v1(RegisterClass::SIMD, 1);
        constexpr PhysicalRegister v2(RegisterClass::SIMD, 2);
        constexpr PhysicalRegister v3(RegisterClass::SIMD, 3);
        constexpr PhysicalRegister v4(RegisterClass::SIMD, 4);
        constexpr PhysicalRegister v5(RegisterClass::SIMD, 5);

        constinit thread_local ThreadState *expected_trusted_handler_thread =
            nullptr;

        constexpr TrustedHandlerEffects ReentrantEffects =
            TrustedHandlerEffects::Allocate |
            TrustedHandlerEffects::MutateExistingObjects |
            TrustedHandlerEffects::CallPython |
            TrustedHandlerEffects::MayEnterSafepoint;

        Value test_trusted_binary_handler(ThreadState *thread, Value lhs,
                                          Value rhs)
        {
            if(thread != expected_trusted_handler_thread)
            {
                return Value::not_present();
            }
            return Value::from_smi(lhs.get_smi() + rhs.get_smi());
        }

        MachineAddress no_side_exit_thunk() { return MachineAddress::null(); }

        AArch64RuntimeTargets no_runtime_targets()
        {
            const MachineAddress unused = MachineAddress::null();
            return {unused, {unused, unused, unused}, unused};
        }

        AArch64RuntimeTargets side_exit_targets(MachineAddress thunk)
        {
            auto targets = no_runtime_targets();
            targets.side_exit_thunk = thunk;
            return targets;
        }

        AArch64RuntimeTargets stub_targets(test::VmTestContext &context)
        {
            const AArch64Stubs *stubs =
                context.vm().aarch64_stubs(*context.thread()).value();
            auto targets = no_runtime_targets();
            targets.stubs = stubs->entries();
            return targets;
        }

        extern "C" PRESERVE_NONE uint64_t cl_test_enter_jit(
            Value function, const uint64_t *args, const uint8_t *pc,
            uintptr_t entry, CodeObject *code, ThreadState *thread);
        extern "C" PRESERVE_NONE Value cl_test_call_interpreted(
            Value function, const Value *args, size_t padded_bytes,
            uintptr_t entry, CodeObject *, ThreadState *thread);
        extern "C" Value cl_test_marker_without_lr(ThreadState *, Value);
        extern "C" void cl_test_guard_exit();
        extern "C" uint64_t cl_test_guard_result()
        {
            return static_cast<uint64_t>(Value::Ellipsis().as.integer);
        }

        struct JitReturnSafepointObservation
        {
            CodeObject *caller;
            Value target;
            bool observed = false;
        };

        void
        observe_jit_return_safepoint(void *context, ThreadState *thread,
                                     Value accumulator, Value *fp,
                                     CodeObject *code, uint32_t pc_offset,
                                     const PublishedFrameState &scan_record)
        {
            auto *observation =
                static_cast<JitReturnSafepointObservation *>(context);
            if(code != observation->caller ||
               Bytecode(code->code[pc_offset]) != Bytecode::Return)
            {
                return;
            }
            observation->observed = true;
            EXPECT_EQ(observation->target, accumulator);
            EXPECT_EQ(observation->target,
                      scan_record.accumulator_or_not_present);
            EXPECT_EQ(fp, scan_record.frame_pointer);
            EXPECT_EQ(code->interpreted_pc_for_offset(pc_offset),
                      scan_record.resume_pc);
            auto roots = cl::test::collect_thread_roots(*thread);
            EXPECT_TRUE(roots.contains(observation->target.as.ptr));
        }

        uint32_t instruction_at(const void *code, size_t index)
        {
            uint32_t result;
            std::memcpy(&result,
                        static_cast<const uint8_t *>(code) +
                            index * sizeof(uint32_t),
                        sizeof(result));
            return result;
        }

        size_t first_conditional_branch_index(const PublishedCode &code)
        {
            const void *instructions =
                reinterpret_cast<const void *>(code.entry().bits());
            size_t instruction_count =
                code.encoded_code_size() / sizeof(uint32_t);
            for(size_t index = 0; index < instruction_count; ++index)
            {
                if((instruction_at(instructions, index) & 0xff000010u) ==
                   0x54000000u)
                {
                    return index;
                }
            }
            return instruction_count;
        }

        size_t unconditional_branch_count(const PublishedCode &code)
        {
            size_t count = 0;
            const void *instructions =
                reinterpret_cast<const void *>(code.entry().bits());
            size_t instruction_count =
                code.encoded_code_size() / sizeof(uint32_t);
            for(size_t index = 0; index < instruction_count; ++index)
            {
                uint32_t instruction = instruction_at(instructions, index);
                if((instruction & 0xfc000000u) == 0x14000000u)
                {
                    ++count;
                }
            }
            return count;
        }

        PublishedCode publish_allocation(CodeCache &cache,
                                         CodeAllocation &allocation,
                                         size_t tagged_value_count)
        {
            EXPECT_TRUE(cache.publish(allocation));
            return PublishedCode(allocation.code, allocation.constant_pool(),
                                 allocation.constant_pool_address(),
                                 tagged_value_count,
                                 allocation.encoded_code_size(),
                                 FrameLayout(0, 0, 0), ReferenceMapTable{});
        }

        void publish_with_safepoint_on_compiled_entry(ThreadState &thread,
                                                      CodeObject &code,
                                                      JitCodeObject &compiled)
        {
            ASSERT_EQ(compiled.frame_layout().frame_size_in_slots(), 0u);
            AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
            // This single-threaded stub raises a bare poll with one byte store.
            static_assert(sizeof(std::atomic<bool>) == 1);
            static_assert(std::atomic<bool>::is_always_lock_free);
            auto &requests = thread.get_machine()->safepoint_requests();
            assembler.mov(XRegister(16), reinterpret_cast<uintptr_t>(
                                             requests.pending_address()));
            assembler.mov(WRegister(17), uint32_t{1});
            constexpr uint32_t StoreSafepointByte =
                0x39000211;  // strb w17, [x16]
            assembler.emitter().emit_bytes(&StoreSafepointByte,
                                           sizeof(StoreSafepointByte));

            // Reserve the future interpreter frame while poisoning it.
            const uint32_t below =
                code.get_interpreter_below_fp_slots() * sizeof(Value);
            const uint32_t reserve = below + (2 * FrameAboveFpSlots +
                                              code.get_padded_n_parameters()) *
                                                 sizeof(Value);
            assembler.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp,
                                            reserve);
            assembler.emit_arithmetic_imm12(ArithmeticOp::Add, XRegister(21),
                                            xsp, below);
            // Poison only the slots outside the snapshot. A side exit must
            // initialize them before its first interpreter safepoint.
            assembler.mov(XRegister(17),
                          uint64_t(Value::from_smi(73).as.integer));
            for(uint32_t slot = code.n_locals + code.n_temporaries + 1;
                slot <= code.get_interpreter_below_fp_slots(); ++slot)
            {
                assembler.str(XRegister(17), XRegister(21),
                              -int64_t(slot) * int64_t(sizeof(Value)));
            }
            assembler.emit_arithmetic_imm12(ArithmeticOp::Add, xsp, xsp,
                                            reserve);
            // Model a direct caller that leaves unrelated bits in x20.
            if(code.n_freevars == 0)
                assembler.mov(XRegister(20), XRegister(17));
            assembler.mov(XRegister(16), compiled.entry().bits());
            assembler.emit_br(XRegister(16));

            auto allocation = assembler.emitter().finalize(thread.code_cache());
            ASSERT_TRUE(allocation);
            ASSERT_TRUE(thread.code_cache().publish(allocation.value()));
            auto &entry = allocation.value();
            code.publish_jit_code(thread.make_internal_raw<JitCodeObject>(
                thread.get_machine(), &code, entry.code,
                compiled.interpreter_tail_entry_thunk(), entry.constant_pool(),
                assembler.emitter().tagged_value_count(),
                entry.encoded_code_size(), compiled.frame_layout(),
                ReferenceMapTable{}));
        }

        HandAssignedLocations
        assign_program_values_to_x0(const ControlFlowGraph &graph)
        {
            HandAssignedLocations locations;
            for(Block *block: graph.blocks())
            {
                for(Instruction parameter: block->parameters())
                {
                    locations.assign_result(parameter.id(),
                                            PhysicalLocation::reg(x0));
                }
                for(Instruction instruction: block->instructions())
                {
                    if(instruction.result_class() == ResultClass::ProgramValue)
                    {
                        locations.assign_result(instruction.id(),
                                                PhysicalLocation::reg(x0));
                    }
                }
            }
            return locations;
        }

        uint64_t
        execute_published_jit(const PublishedCode &code,
                              std::initializer_list<uint64_t> argument_bits,
                              ThreadState *thread = nullptr)
        {
            std::array<uint64_t, MaxRegisterEntryParameters> args{};
            if(argument_bits.size() > args.size())
                fatal("test JIT entry requires register arguments");
            std::copy(argument_bits.begin(), argument_bits.end(), args.begin());
            return cl_test_enter_jit(Value::not_present(), args.data(), nullptr,
                                     code.entry().bits(), nullptr, thread);
        }

        struct ManagedCallObserver : JitCompilationObserver
        {
            size_t direct_calls = 0;
            size_t indirect_calls = 0;
            size_t native_calls = 0;

            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                for(const Block *block: graph.blocks())
                    for(Instruction instruction: block->instructions())
                    {
                        EXPECT_NE(
                            InstructionKind::ResumeInInterpreterWithSideExit,
                            instruction.kind());
                        if(instruction.kind() ==
                           InstructionKind::DirectManagedCallWithRefMap)
                            ++direct_calls;
                        if(instruction.kind() ==
                           InstructionKind::IndirectManagedCallWithRefMap)
                            ++indirect_calls;
                        if(instruction.kind() ==
                               InstructionKind::NoSafepointCall ||
                           instruction.kind() ==
                               InstructionKind::NativeCallWithRefMap)
                            ++native_calls;
                    }
            }
        };

        class PythonJitExecutionFixture
        {
        public:
            PythonJitExecutionFixture() : activation_scope_(thread_) {}

            void execute_module(const wchar_t *source)
            {
                CodeObject *code = context_.compile_file(source);
                module_ = code->get_defining_module().extract();
                (void)context_.thread()->run_clovervm_code_object(code);
            }

            Result<void, JitCompilationError>
            jit_compile(const wchar_t *function_name,
                        const JitCompilerOptions &options = {})
            {
                TValue<Function> target = function(function_name);
                CodeObject *code = target.extract()->code_object.extract();
                auto compilation =
                    compile_jit_code(*context_.thread(), *code, options);
                if(!compilation)
                {
                    return Result<void, JitCompilationError>::error(
                        std::move(compilation).error());
                }
                code->publish_jit_code(std::move(compilation).value());
                return Result<void, JitCompilationError>::ok();
            }

            template <typename... Args>
            Value call(const wchar_t *function_name, Args... args)
            {
                return context_.thread()->call_clovervm_function(
                    function(function_name), args...);
            }

            CodeObject *code_object(const wchar_t *function_name) const
            {
                return function(function_name).extract()->code_object.extract();
            }

            bool is_jit_compiled(const wchar_t *function_name) const
            {
                return function(function_name)
                    .extract()
                    ->code_object.extract()
                    ->has_jit_code();
            }

            ThreadState *thread() { return context_.thread(); }

            TValue<Function> function(const wchar_t *name) const
            {
                assert(module_ != nullptr);
                Value value =
                    module_->get_own_property(interned_string(thread_, name));
                assert(has_native_layout<Function>(value));
                return TValue<Function>::from_oop(native_cast<Function>(value));
            }

        private:
            test::VmTestContext context_;
            ThreadState *const thread_ = context_.thread();
            ThreadState::ActivationScope activation_scope_;
            StackHeapRoot<ModuleObject> module_{thread_};
        };

        // Confirm collection happened while the compiled caller was suspended,
        // so falling back to the interpreter before the call cannot pass.
        void expect_moved_operand_on_return(PythonJitExecutionFixture &fixture,
                                            const wchar_t *caller,
                                            StackRoot<> &operand)
        {
            ThreadState *thread = fixture.thread();
            const int64_t before = operand.raw_value().as.integer;
            auto maps = fixture.code_object(caller)
                            ->get_jit_code()
                            ->reference_maps()
                            .entries();
            ASSERT_EQ(2u, maps.size());
            struct Observation
            {
                ThreadState *thread;
                MachineAddress call;
                bool suspended = false;
            } state{thread, maps.back().pc};
            VirtualMachine &vm = *thread->get_machine();
            vm.set_safepoint_trace_observer_for_testing(
                [](void *opaque, const gc::CloverHeapAdapter &) {
                    auto &seen = *static_cast<Observation *>(opaque);
                    const NativeStackWalk *walk = seen.thread->published_walk();
                    ASSERT_NE(nullptr, walk);
                    walk->visit_frames([&](Value *, const char *pc,
                                           const Value *, const Value *) {
                        seen.suspended |=
                            cl::detail::MachineAddressAccess::from_pointer(
                                pc) == seen.call;
                    });
                },
                &state);
            Value result = fixture.call(caller);
            vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
            EXPECT_TRUE(state.suspended);
            EXPECT_NE(before, operand.raw_value().as.integer);
            EXPECT_EQ(operand.raw_value(), result);
        }
    }  // namespace

    TEST(AArch64Execution, SliceEqualityCallbacksAndInvalidation)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class Truth:
    def __bool__(self):
        return True
class Field:
    def __eq__(self, other):
        return Truth()
a = slice(Field(), 5, None)
b = slice(Field(), 5, None)
def eq():
    return a == b
def ne():
    return a != b
def false_truth(self):
    return False
def replace_truth():
    Truth.__bool__ = false_truth
def delete_truth():
    del Truth.__bool__
def delete_equality():
    del Field.__eq__
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        EXPECT_EQ(Value::True(), fixture.call(L"eq"));
        EXPECT_EQ(Value::False(), fixture.call(L"ne"));
        ASSERT_TRUE(fixture.jit_compile(L"eq"));
        ASSERT_TRUE(fixture.jit_compile(L"ne"));
        EXPECT_TRUE(fixture.is_jit_compiled(L"eq"));
        EXPECT_TRUE(fixture.is_jit_compiled(L"ne"));
        EXPECT_EQ(Value::True(), fixture.call(L"eq"));
        EXPECT_EQ(Value::False(), fixture.call(L"ne"));
        EXPECT_EQ(Value::None(), fixture.call(L"replace_truth"));
        EXPECT_EQ(Value::False(), fixture.call(L"eq"));
        EXPECT_EQ(Value::True(), fixture.call(L"ne"));
        EXPECT_EQ(Value::None(), fixture.call(L"delete_truth"));
        EXPECT_EQ(Value::True(), fixture.call(L"eq"));
        EXPECT_EQ(Value::False(), fixture.call(L"ne"));
        EXPECT_EQ(Value::None(), fixture.call(L"delete_equality"));
        EXPECT_EQ(Value::False(), fixture.call(L"eq"));
        EXPECT_EQ(Value::True(), fixture.call(L"ne"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, SharedStubsBelongToTheVM)
    {
        test::VmTestContext first;
        test::VmTestContext second;
        VirtualMachine *vm = first.thread()->get_machine();
        auto stubs = vm->aarch64_stubs(*first.thread());
        ASSERT_TRUE(stubs);
        ThreadState *child = vm->make_new_thread();
        auto shared = vm->aarch64_stubs(*child);
        ASSERT_TRUE(shared);
        EXPECT_EQ(*stubs, *shared);
        vm->pop_thread_for_testing();
        auto separate =
            second.thread()->get_machine()->aarch64_stubs(*second.thread());
        ASSERT_TRUE(separate);
        EXPECT_NE(*stubs, *separate);
    }

    static void check_stub_registers(HeapObject *owner)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        auto stubs = context.vm().aarch64_stubs(*thread);
        ASSERT_TRUE(stubs);

        // Keep the buffer address on the stack so all allocatable registers
        // can hold distinct values across the stub call.
        CodeCache cache;
        AArch64MacroAssembler a(AArch64ValuePoolMode::NearLiteral);
        constexpr XRegister buffer(16);
        a.push_frame_record();
        a.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp, 16);
        a.str(XRegister(0), xsp, 0);
        auto transfer = [&](LoadStoreOp op) {
            a.ldr(buffer, xsp, 0);
            for(int i = 0; i <= 28; ++i)
                if(i < 16 || (i >= 19 && i <= 24) || i >= 26)
                    a.emit_load_store_unsigned_offset(op, XRegister(i), buffer,
                                                      i * 8);
            for(int i = 0; i < 30; i += 2)
                if(i < 8 || i >= 16)
                    a.emit_load_store_pair(op, DRegister(i), DRegister(i + 1),
                                           buffer,
                                           (AArch64TransitionSIMDBase + i) * 8);
        };
        transfer(LoadStoreOp::Load);
        if(owner)
        {
            a.mov(XRegister(17), reinterpret_cast<uintptr_t>(owner));
            a.bl((*stubs)->entries().remember);
        }
        else
            a.bl((*stubs)->entries().poll);
        transfer(LoadStoreOp::Store);
        a.pop_frame_record();
        a.emit_ret();
        auto code = a.emitter().finalize(cache);
        ASSERT_TRUE(code);
        ASSERT_TRUE(cache.publish(*code));

        std::array<uint64_t, AArch64TransitionRegisterSlotCount> registers;
        for(size_t i = 0; i < registers.size(); ++i)
            registers[i] = 0xfeedface00000000ULL + i;
        const auto expected = registers;
        std::array<uint64_t, MaxRegisterEntryParameters> args{
            reinterpret_cast<uintptr_t>(registers.data())};
        context.vm().clear_safepoint_request();
        if(!owner)
            context.vm().safepoint_requests().request_poll_for_testing();
        cl_test_enter_jit(Value::not_present(), args.data(), nullptr,
                          code.value().code.execute_address().bits(), nullptr,
                          thread);
        EXPECT_FALSE(thread->safepoint_requested());
        EXPECT_EQ(expected, registers);
        if(owner)
            EXPECT_EQ(HeapGenerationState::OldRemembered,
                      owner->generation_state());
    }

    TEST(AArch64Execution, PollStubPreservesAllocatorRegisters)
    {
        check_stub_registers(nullptr);
    }

    TEST(AArch64Execution, RememberStubPreservesAllocatorRegisters)
    {
        HeapObject owner;
        owner.set_generation_state(HeapGenerationState::Old);
        check_stub_registers(&owner);
    }

    static void check_collecting_poll(ThreadState *thread)
    {
        VirtualMachine &vm = *thread->get_machine();
        auto stubs = vm.aarch64_stubs(*thread);
        ASSERT_TRUE(stubs);
        AArch64MacroAssembler a(AArch64ValuePoolMode::NearLiteral);
        a.push_frame_record();
        a.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp, 16);
        // Four independent roots in X0, X21, X24 and FP[-1]. X4 is a raw
        // pointer to the output buffer, outside the reference map.
        a.mov(XRegister(21), XRegister(1));
        a.mov(XRegister(24), XRegister(3));
        a.str(XRegister(2), xsp, 8);
        Label continuation = a.emitter().make_label();
        a.bl((*stubs)->entries().poll);
        a.emitter().resolve(continuation);
        a.ldr(XRegister(2), xsp, 8);
        a.str(XRegister(0), XRegister(4), 0);
        a.str(XRegister(21), XRegister(4), 8);
        a.str(XRegister(2), XRegister(4), 16);
        a.str(XRegister(24), XRegister(4), 24);
        a.pop_frame_record();
        a.emit_ret();

        CodeCache &cache = thread->code_cache();
        auto allocation = a.emitter().finalize(cache);
        ASSERT_TRUE(allocation);
        CodeAllocation &code = allocation.value();
        const MachineAddress entry = code.code.execute_address();
        const MachineAddress pc =
            entry.offset_by(a.emitter().label_offset(continuation));
        ReferenceMapTableBuilder maps;
        ASSERT_TRUE(maps.add(pc, std::array{-1}, 1u | (1u << 21) | (1u << 24)));
        ASSERT_TRUE(cache.publish(code));

        // The mapped frame is the only root for both the owner and the floats.
        struct Observation
        {
            JitCodeObject *owner;
            std::array<HeapObject *, 4> originals{};
            std::array<HeapObject *, 4> forwarded{};
            unsigned collections = 0;
        } state{thread->make_internal_raw<JitCodeObject>(
            &vm, nullptr, code.code,
            select_aarch64_interpreter_tail_jit_entry_thunk(4),
            code.constant_pool(), 0, code.encoded_code_size(),
            FrameLayout(0, 1, 0), maps.finalize())};
        std::array<HeapObject *, 4> resumed{};
        std::array<uint64_t, MaxRegisterEntryParameters> args{};
        for(size_t i = 0; i < resumed.size(); ++i)
        {
            state.originals[i] = thread->make_object_raw<Float>(i + 1);
            args[i] = reinterpret_cast<uintptr_t>(state.originals[i]);
        }
        args[4] = reinterpret_cast<uintptr_t>(resumed.data());
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &marks) {
                auto &observed = *static_cast<Observation *>(opaque);
                ASSERT_EQ(1u, ++observed.collections);
                EXPECT_TRUE(marks.is_marked(observed.owner));
                for(size_t i = 0; i < observed.originals.size(); ++i)
                {
                    HeapObject *copy =
                        marks.forwarded_to(observed.originals[i]);
                    ASSERT_NE(nullptr, copy);
                    EXPECT_NE(observed.originals[i], copy);
                    observed.forwarded[i] = copy;
                }
            },
            &state);
        vm.request_collection(CollectionKind::Full);
        cl_test_enter_jit(Value::not_present(), args.data(), nullptr,
                          entry.bits(), nullptr, thread);
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_EQ(1u, state.collections);
        EXPECT_EQ(state.forwarded, resumed);
        EXPECT_EQ(state.owner, vm.lookup_reference_map(pc).owner);
        EXPECT_EQ(nullptr, thread->published_walk());
    }

    TEST(AArch64Execution, PollStubResumesWithRelocatedRoots)
    {
        // Enter through the interpreter to give the native walk a real
        // outermost return boundary.
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        TValue<Function> probe =
            make_intrinsic_function(&context.vm(),
                                    [](ThreadState *current) -> Value {
                                        check_collecting_poll(current);
                                        return Value::True();
                                    })
                .value();
        EXPECT_EQ(Value::True(), thread->call_clovervm_function(probe));
    }

    static void check_compiled_poll(ThreadState *thread)
    {
        VirtualMachine &vm = *thread->get_machine();
        CompilationSession session{*thread};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<PollInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        ControlFlowGraph *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto compiled = compile_to_aarch64(
            session, *graph, thread->code_cache(), no_side_exit_thunk(), {});
        ASSERT_TRUE(compiled);
        PublishedCode &code = compiled.value();
        thread->make_internal_raw<JitCodeObject>(
            &vm, nullptr, code.code(),
            select_aarch64_interpreter_tail_jit_entry_thunk(1),
            code.constant_pool(), code.tagged_value_count(),
            code.encoded_code_size(), code.frame_layout(),
            code.take_reference_maps());

        // The independent root gives us the expected address after relocation.
        StackHeapRoot<Float> expected(thread,
                                      thread->make_object_raw<Float>(42.0));
        const uintptr_t original = reinterpret_cast<uintptr_t>(expected.get());
        vm.stop_forcing_safepoints();
        vm.clear_safepoint_request();
        auto saved = thread->transition_execution_context().saved_gprs();
        saved[0] = 0;
        EXPECT_EQ(original, execute_published_jit(code, {original}, thread));
        EXPECT_EQ(0u, saved[0]);  // No stub entry.

        vm.safepoint_requests().request_poll_for_testing();
        EXPECT_EQ(original, execute_published_jit(code, {original}, thread));
        EXPECT_FALSE(thread->safepoint_requested());
        EXPECT_EQ(original, saved[0]);

        vm.request_collection(CollectionKind::Full);
        const uint64_t resumed =
            execute_published_jit(code, {original}, thread);
        EXPECT_NE(original, resumed);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(expected.get()), resumed);
        EXPECT_EQ(nullptr, thread->published_walk());
    }

    TEST(AArch64Execution, CompiledPollSkipsServicesAndResumesAfterRelocation)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        TValue<Function> probe =
            make_intrinsic_function(&context.vm(),
                                    [](ThreadState *current) -> Value {
                                        check_compiled_poll(current);
                                        return Value::True();
                                    })
                .value();
        EXPECT_EQ(Value::True(), thread->call_clovervm_function(probe));
    }

    TEST(AArch64Execution, BoxF64StubPreservesRegistersAtExactFitAndRefill)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        auto stubs = context.vm().aarch64_stubs(*thread);
        ASSERT_TRUE(stubs);

        // Bridge the native ABI to the managed one and capture every
        // caller-save register available to the allocator, including the input
        // double.
        CodeCache cache;
        AArch64MacroAssembler a(AArch64ValuePoolMode::NearLiteral);
        constexpr XRegister buffer(19), ts(25), lr(30);
        a.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp, 32);
        a.str(buffer, xsp, 0);
        a.str(ts, xsp, 8);
        a.str(lr, xsp, 16);
        a.mov(ts, XRegister(0));
        a.mov(buffer, XRegister(1));
        for(unsigned i = 1; i <= 15; ++i)
            a.ldr(XRegister(i), buffer, i * 8);
        for(unsigned i = 0; i < 30; ++i)
            if(i < 8 || i >= 16)
                a.ldr(DRegister(i), buffer, (32 + i) * 8);
        a.bl((*stubs)->entries().box_f64);
        for(unsigned i = 1; i <= 15; ++i)
            a.str(XRegister(i), buffer, i * 8);
        for(unsigned i = 0; i < 30; ++i)
            if(i < 8 || i >= 16)
                a.str(DRegister(i), buffer, (32 + i) * 8);
        a.ldr(buffer, xsp, 0);
        a.ldr(ts, xsp, 8);
        a.ldr(lr, xsp, 16);
        a.emit_arithmetic_imm12(ArithmeticOp::Add, xsp, xsp, 32);
        a.emit_ret();
        auto code = a.emitter().finalize(cache);
        ASSERT_TRUE(code);
        ASSERT_TRUE(cache.publish(*code));
        using Call = Value (*)(ThreadState *, uint64_t *);
        Call call =
            reinterpret_cast<Call>(code.value().code.execute_address().bits());

        YoungBumpAllocator &young = thread->young_allocator_for_testing();
        constexpr size_t capacity = DefaultSlabSize - value_ptr_granularity;
        for(size_t i = 0; i <= capacity / sizeof(Float) &&
                          young.active_bytes() != capacity - sizeof(Float);
            ++i)
            (void)box_float(thread, 0);
        ASSERT_EQ(capacity - sizeof(Float), young.active_bytes());
        const size_t slabs = young.space().ordinary_slab_count();
        const size_t used = young.bytes_used();
        context.vm().clear_safepoint_request();
        context.vm().set_allocation_budget_for_testing(DefaultSlabSize);
        context.vm().request_collection(CollectionKind::Minor);
        std::array<uint64_t, 64> registers;
        for(size_t i = 0; i < registers.size(); ++i)
            registers[i] = 0xfeedface00000000ULL + i;
        registers[32] = 0x8000000000000000ULL;
        auto expected = registers;
        StackRoot<Value> exact(thread, call(thread, registers.data()));
        EXPECT_EQ(expected, registers);
        EXPECT_EQ(used + sizeof(Float), young.bytes_used());
        EXPECT_EQ(slabs, young.space().ordinary_slab_count());
        EXPECT_FALSE(context.vm().safepoint_requests().requested(
            SafepointAction::AllocationPressure));
        ASSERT_TRUE(has_native_layout<Float>(exact.raw_value()));
        Float *object = exact.raw_value().get_ptr<Float>();
        EXPECT_EQ(expected[32], std::bit_cast<uint64_t>(object->value()));
        EXPECT_EQ(object->get_shape(),
                  thread->class_for_native_layout(Float::native_layout)
                      ->get_instance_root_shape());
        EXPECT_EQ(nullptr, object->overflow_storage.get());
        EXPECT_TRUE(is_young(object->generation_state()));

        registers[32] = 0x7ff8000000001234ULL;
        expected = registers;
        auto saved = thread->transition_execution_context().register_file();
        const std::vector<uint64_t> before(saved.begin(), saved.end());
        StackRoot<Value> refill(thread, call(thread, registers.data()));
        EXPECT_TRUE(std::ranges::equal(before, saved));
        EXPECT_EQ(expected, registers);
        EXPECT_EQ(used + 2 * sizeof(Float), young.bytes_used());
        EXPECT_EQ(slabs + 1, young.space().ordinary_slab_count());
        EXPECT_TRUE(context.vm().safepoint_requests().requested(
            SafepointAction::AllocationPressure));
        EXPECT_TRUE(context.vm().safepoint_requests().requested(
            SafepointAction::ExplicitMinorCollection));
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(0x8000000000000000ULL,
                  std::bit_cast<uint64_t>(
                      exact.raw_value().get_ptr<Float>()->value()));
        EXPECT_EQ(expected[32],
                  std::bit_cast<uint64_t>(
                      refill.raw_value().get_ptr<Float>()->value()));
        EXPECT_FALSE(
            is_young(exact.raw_value().get_ptr<Float>()->generation_state()));
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(AArch64Execution, OmitsUnconditionalBranchToFallthroughBlock)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        ParameterInstruction input =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(input)};
        BlockEdge *edge = builder.make_block_edge(entry, target, arguments);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        ParameterInstruction result =
            builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();
        const EffectiveAssignments locations =
            assign_program_values_to_x0(*graph).finish(*graph);

        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());

        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();
        ASSERT_EQ(sizeof(uint32_t), code.encoded_code_size());
        const void *entry_address =
            reinterpret_cast<const void *>(code.entry().bits());
        EXPECT_EQ(0xd65f03c0u, instruction_at(entry_address, 0));  // ret
        constexpr uint64_t input_bits = 0x123456789abcdef0;
        EXPECT_EQ(input_bits, execute_published_jit(code, {input_bits}));
    }

    TEST(AArch64Execution, MaterializesNotPresent)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        NotPresentInstruction value =
            builder.emplace_instruction<NotPresentInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        ControlFlowGraph *graph = builder.finalize();
        const EffectiveAssignments locations =
            assign_program_values_to_x0(*graph).finish(*graph);
        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        // Poison incoming argument registers: the definition must write its
        // sentinel rather than expose whatever previously occupied x0.
        EXPECT_EQ(static_cast<uint64_t>(Value::not_present().as.integer),
                  execute_published_jit(code, {0x12345678, 0xabcdef00}));
    }

    TEST(AArch64Execution, WriteBarriersRememberOnlyEligibleOwners)
    {
        auto check = []<typename Barrier>() {
            test::VmTestContext context;
            ThreadState *thread = context.thread();
            ThreadState::ActivationScope active(thread);
            CompilationSession session{*thread};
            auto builder = GraphBuilder::machine(session, {});
            Block *entry = builder.emplace_block();
            auto base = builder.emplace_parameter<ParameterInstruction>(entry);
            auto child = builder.emplace_parameter<ParameterInstruction>(entry);
            constexpr bool owner_only =
                std::is_same_v<Barrier, WriteBarrierOwnerOnlyInstruction>;
            auto barrier = [&] {
                if constexpr(owner_only)
                    return builder.emplace_instruction<Barrier>(
                        entry, TaggedValueRef(base));
                else
                    return builder.emplace_instruction<Barrier>(
                        entry, TaggedValueRef(base), TaggedValueRef(child));
            }();
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(barrier));
            auto *graph = builder.finalize();
            HandAssignedLocations occurrences;
            occurrences.assign_result(base.id(), PhysicalLocation::reg(x0));
            occurrences.assign_result(child.id(), PhysicalLocation::reg(x1));
            occurrences.assign_result(barrier.id(), PhysicalLocation::reg(x0));
            const auto locations = std::move(occurrences).finish(*graph);
            CodeCache cache;
            auto code = emit_aarch64_from_cfg(*graph, locations, cache,
                                              stub_targets(context));
            ASSERT_TRUE(code);
            StackRoot<> owner(thread, box_float(thread, 2.5));
            auto run = [&](Value value, HeapGenerationState expected) {
                const uintptr_t address =
                    static_cast<uintptr_t>(owner.raw_value().as.integer);
                EXPECT_EQ(
                    address,
                    execute_published_jit(
                        *code,
                        {address, static_cast<uint64_t>(value.as.integer)},
                        thread));
                EXPECT_EQ(
                    expected,
                    owner.raw_value().get_ptr<Float>()->generation_state());
            };

            Value immortal = Value::from_oop(
                context.vm().make_immortal_object_raw<Float>(3.5));
            run(owner.raw_value(), HeapGenerationState::Young);
            ASSERT_TRUE(context.collect_at_safepoint());
            ASSERT_EQ(HeapGenerationState::Old,
                      owner.raw_value().get_ptr<Float>()->generation_state());
            constexpr auto after_immediate =
                owner_only ? HeapGenerationState::OldRemembered
                           : HeapGenerationState::Old;
            run(Value::None(), after_immediate);
            run(immortal, after_immediate);
            run(owner.raw_value(), after_immediate);
            Value young = box_float(thread, 1.5);
            run(young, HeapGenerationState::OldRemembered);
            run(young, HeapGenerationState::OldRemembered);
        };
        check.operator()<WriteBarrierChildFirstInstruction>();
        check.operator()<WriteBarrierOwnerFirstInstruction>();
        check.operator()<WriteBarrierOwnerOnlyInstruction>();
    }

    TEST(AArch64Execution, LoadsTaggedValuesAcrossScaledOffsetLimit)
    {
        std::vector<Value> slots(4097, Value::None());
        for(size_t index: {4095u, 4096u})
        {
            slots[index] = Value::from_smi(index);
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            Block *entry = builder.emplace_block();
            ParameterInstruction base =
                builder.emplace_parameter<ParameterInstruction>(entry);
            LoadTaggedValueInstruction load =
                builder.emplace_instruction<LoadTaggedValueInstruction>(
                    entry, TaggedValueRef(base),
                    static_cast<int64_t>(index * sizeof(Value)));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(load));
            ControlFlowGraph *graph = builder.finalize();
            const EffectiveAssignments locations =
                assign_program_values_to_x0(*graph).finish(*graph);
            CodeCache cache;
            auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                                  no_runtime_targets());
            ASSERT_TRUE(emission);
            PublishedCode code = std::move(emission).value();
            EXPECT_EQ(static_cast<uint64_t>(slots[index].as.integer),
                      execute_published_jit(
                          code, {reinterpret_cast<uintptr_t>(slots.data())}));
        }
    }

    TEST(AArch64Execution, ExecutesBinaryLogicalSMIFamily)
    {
        auto execute = []<typename Operation>(Value lhs, Value rhs) {
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            Block *entry = builder.emplace_block();
            ParameterInstruction lhs_parameter =
                builder.emplace_parameter<ParameterInstruction>(entry);
            ParameterInstruction rhs_parameter =
                builder.emplace_parameter<ParameterInstruction>(entry);
            Operation result = builder.emplace_instruction<Operation>(
                entry, TaggedValueRef(lhs_parameter),
                TaggedValueRef(rhs_parameter));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(result));
            ControlFlowGraph *graph = builder.finalize();

            HandAssignedLocations occurrences;
            occurrences.assign_result(lhs_parameter.id(),
                                      PhysicalLocation::reg(x0));
            occurrences.assign_result(rhs_parameter.id(),
                                      PhysicalLocation::reg(x1));
            occurrences.assign_result(result.id(), PhysicalLocation::reg(x0));
            const EffectiveAssignments locations =
                std::move(occurrences).finish(*graph);

            CodeCache cache;
            auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                                  no_runtime_targets());
            EXPECT_TRUE(emission);
            PublishedCode code = std::move(emission).value();
            return execute_published_jit(
                code, {static_cast<uint64_t>(lhs.as.integer),
                       static_cast<uint64_t>(rhs.as.integer)});
        };

        Value lhs = Value::from_smi(6);
        Value rhs = Value::from_smi(3);
        EXPECT_EQ(static_cast<uint64_t>(Value::from_smi(2).as.integer),
                  execute.operator()<AndSMIInstruction>(lhs, rhs));
        EXPECT_EQ(static_cast<uint64_t>(Value::from_smi(7).as.integer),
                  execute.operator()<OrrSMIInstruction>(lhs, rhs));
        EXPECT_EQ(static_cast<uint64_t>(Value::from_smi(5).as.integer),
                  execute.operator()<EorSMIInstruction>(lhs, rhs));
    }

    TEST(AArch64Execution, ExecutesBinaryComparisonF64Family)
    {
        auto execute = []<typename Comparison>(double lhs, double rhs) {
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            Block *entry = builder.emplace_block();
            ParameterF64Instruction lhs_parameter =
                builder.emplace_parameter<ParameterF64Instruction>(entry);
            ParameterF64Instruction rhs_parameter =
                builder.emplace_parameter<ParameterF64Instruction>(entry);
            Comparison result = builder.emplace_instruction<Comparison>(
                entry, F64Ref(lhs_parameter), F64Ref(rhs_parameter));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(result));
            ControlFlowGraph *graph = builder.finalize();

            HandAssignedLocations occurrences;
            occurrences.assign_result(lhs_parameter.id(),
                                      PhysicalLocation::reg(v0));
            occurrences.assign_result(rhs_parameter.id(),
                                      PhysicalLocation::reg(v1));
            occurrences.assign_result(result.id(), PhysicalLocation::reg(x0));
            occurrences.assign_temporary(result.id(), 0,
                                         PhysicalLocation::reg(x1));
            const EffectiveAssignments locations =
                std::move(occurrences).finish(*graph);

            CodeCache cache;
            auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                                  no_runtime_targets());
            EXPECT_TRUE(emission);
            PublishedCode code = std::move(emission).value();
            using Function = uint64_t (*)(double, double);
            Function function = reinterpret_cast<Function>(code.entry().bits());
            return function(lhs, rhs);
        };

        constexpr double lower = 2.0;
        constexpr double higher = 3.0;
        double nan = std::numeric_limits<double>::quiet_NaN();
        uint64_t true_bits = static_cast<uint64_t>(Value::True().as.integer);
        uint64_t false_bits = static_cast<uint64_t>(Value::False().as.integer);

        EXPECT_EQ(true_bits,
                  execute.operator()<EqualF64Instruction>(lower, lower));
        EXPECT_EQ(false_bits,
                  execute.operator()<EqualF64Instruction>(nan, nan));
        EXPECT_EQ(false_bits,
                  execute.operator()<NotEqualF64Instruction>(lower, lower));
        EXPECT_EQ(true_bits,
                  execute.operator()<NotEqualF64Instruction>(nan, nan));
        EXPECT_EQ(true_bits,
                  execute.operator()<LessF64Instruction>(lower, higher));
        EXPECT_EQ(false_bits,
                  execute.operator()<LessF64Instruction>(nan, higher));
        EXPECT_EQ(true_bits,
                  execute.operator()<LessEqualF64Instruction>(lower, lower));
        EXPECT_EQ(false_bits,
                  execute.operator()<LessEqualF64Instruction>(nan, higher));
        EXPECT_EQ(true_bits,
                  execute.operator()<GreaterF64Instruction>(higher, lower));
        EXPECT_EQ(false_bits,
                  execute.operator()<GreaterF64Instruction>(nan, lower));
        EXPECT_EQ(true_bits, execute.operator()<GreaterEqualF64Instruction>(
                                 higher, higher));
        EXPECT_EQ(false_bits,
                  execute.operator()<GreaterEqualF64Instruction>(nan, lower));
    }

    TEST(AArch64Execution, ExecutesUnboxF64Loads)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        StackRoot<TValue<Float>> lhs(
            context.thread(), context.thread()->make_object_value<Float>(2.5));
        StackRoot<TValue<Float>> equal_rhs(
            context.thread(), context.thread()->make_object_value<Float>(2.5));
        StackRoot<TValue<Float>> unequal_rhs(
            context.thread(), context.thread()->make_object_value<Float>(3.5));

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs_parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs_parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        UnboxF64Instruction unboxed_lhs =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(lhs_parameter));
        UnboxF64Instruction unboxed_rhs =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(rhs_parameter));
        EqualF64Instruction result =
            builder.emplace_instruction<EqualF64Instruction>(
                entry, F64Ref(unboxed_lhs), F64Ref(unboxed_rhs));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(lhs_parameter.id(),
                                  PhysicalLocation::reg(x0));
        occurrences.assign_result(rhs_parameter.id(),
                                  PhysicalLocation::reg(x1));
        occurrences.assign_result(unboxed_lhs.id(), PhysicalLocation::reg(v0));
        occurrences.assign_result(unboxed_rhs.id(), PhysicalLocation::reg(v1));
        occurrences.assign_result(result.id(), PhysicalLocation::reg(x0));
        occurrences.assign_temporary(result.id(), 0, PhysicalLocation::reg(x2));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph);

        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();
        const void *instructions =
            reinterpret_cast<const void *>(code.entry().bits());
        ASSERT_EQ(0u, Float::value_offset() % sizeof(double));
        uint32_t payload_offset =
            static_cast<uint32_t>(Float::value_offset() / sizeof(double)) << 10;
        EXPECT_EQ(0xfd400000u | payload_offset,
                  instruction_at(instructions, 0));
        EXPECT_EQ(0xfd400021u | payload_offset,
                  instruction_at(instructions, 1));

        using Function = uint64_t (*)(uint64_t, uint64_t);
        Function function = reinterpret_cast<Function>(code.entry().bits());
        uint64_t true_bits = static_cast<uint64_t>(Value::True().as.integer);
        uint64_t false_bits = static_cast<uint64_t>(Value::False().as.integer);
        EXPECT_EQ(
            true_bits,
            function(static_cast<uint64_t>(lhs.raw_value().as.integer),
                     static_cast<uint64_t>(equal_rhs.raw_value().as.integer)));
        EXPECT_EQ(false_bits,
                  function(static_cast<uint64_t>(lhs.raw_value().as.integer),
                           static_cast<uint64_t>(
                               unequal_rhs.raw_value().as.integer)));
    }

    TEST(AArch64Execution, LoadsStackMappedBoxF64ArgumentIntoD0)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        ParameterF64Instruction parameter =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction boxed =
            builder.emplace_instruction<BoxF64Instruction>(entry,
                                                           F64Ref(parameter));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(boxed));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(parameter.id(),
                                  PhysicalLocation::stack(StackLocation(
                                      StackLocationKind::SpillSlot, -8)));
        occurrences.assign_result(boxed.id(), PhysicalLocation::reg(x0));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph, FrameLayout(0, 1, 0));

        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();
        const void *instructions =
            reinterpret_cast<const void *>(code.entry().bits());
        EXPECT_EQ(0xfc5f83a0u, instruction_at(instructions, 3));
    }

    TEST(AArch64Execution, EmitsFramedPollWithExactContinuation)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        const ReferenceMapId id = builder.emplace_reference_map();
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<PollWithRefMapInstruction>(entry, id);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        auto allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const Block *block = output.graph->normal_entry_block();
        ASSERT_EQ(2u, block->instructions().size());
        Instruction poll = block->instruction_at(0);
        ASSERT_EQ(InstructionKind::PollWithRefMap, poll.kind());
        EXPECT_EQ(id, poll.reference_map_id());
        EXPECT_EQ(InstructionKind::BareReturn, block->instruction_at(1).kind());
        const auto roots = output.graph->reference_map(id);
        ASSERT_EQ(1u, roots.size());
        EXPECT_EQ(ResolvedLocation::reg(x0), roots.front());

        using cl::detail::MachineAddressAccess;
        test_support::CacheAndPlatform fixture(16);
        auto targets = no_runtime_targets();
        targets.stubs.poll = MachineAddressAccess::from_bits(0x10000100);
        targets.safepoint_pending = MachineAddressAccess::from_bits(0x10001000);
        auto emission = emit_aarch64_from_cfg(*output.graph, output.assignments,
                                              *fixture.cache, targets);
        ASSERT_TRUE(emission);
        const PublishedCode &code = emission.value();
        const void *instructions =
            fixture.platform->last_slab->write_pointer_at(0);
        ASSERT_EQ(36u, code.encoded_code_size());
        EXPECT_EQ(0xa9bf7bfdu, instruction_at(instructions, 0));  // stp fp, lr
        EXPECT_EQ(0xb0000010u, instruction_at(instructions, 2));  // adrp x16
        EXPECT_EQ(0x39400210u,
                  instruction_at(instructions, 3));  // ldrb w16, [x16]
        EXPECT_EQ(0x34000050u, instruction_at(instructions, 4));  // cbz w16, +8
        EXPECT_EQ(0x9400003bu, instruction_at(instructions, 5));  // bl stub
        EXPECT_EQ(0xa8c17bfdu, instruction_at(instructions, 7));  // ldp fp, lr
        auto maps = code.reference_maps().entries();
        ASSERT_EQ(1u, maps.size());
        EXPECT_EQ(code.entry().offset_by(24), maps[0].pc);
        EXPECT_EQ(1u, decode_reference_map(maps[0].map).register_mask);
    }

    TEST(AArch64Execution, BindsDistinctPollMapsAfterFarPoolRetry)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope active(context.thread());
        CompilationSession session{*context.thread()};
        auto builder = GraphBuilder::machine(
            session,
            {ReferenceMap{}, ReferenceMap{{ResolvedLocation::reg(x0)}}});
        Block *entry = builder.emplace_block();
        builder.emplace_instruction<PollWithRefMapInstruction>(
            entry, ReferenceMapId(0));
        auto value = builder.emplace_instruction<ConstInstruction>(
            entry, context.thread()->make_object_value<Float>(1).raw_value());
        builder.emplace_instruction<PollWithRefMapInstruction>(
            entry, ReferenceMapId(1));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        ControlFlowGraph *graph = builder.finalize();
        HandAssignedLocations locations;
        locations.assign_result(value.id(), PhysicalLocation::reg(x0));

        // Force both the pool retry and far flag and stub encodings.
        test_support::CacheAndPlatform fixture(16, 2 * 1024 * 1024);
        auto targets = no_runtime_targets();
        targets.stubs.poll =
            cl::detail::MachineAddressAccess::from_bits(0x1234000000001000);
        targets.safepoint_pending = targets.stubs.poll.offset_by(4096);
        auto emission =
            emit_aarch64_from_cfg(*graph, std::move(locations).finish(*graph),
                                  *fixture.cache, targets);
        ASSERT_TRUE(emission);
        const PublishedCode &code = emission.value();
        auto maps = code.reference_maps().entries();
        ASSERT_EQ(2u, maps.size());
        // Two prologue words, eleven per poll and two for the far pool load.
        EXPECT_EQ(code.entry().offset_by(52), maps[0].pc);
        EXPECT_EQ(code.entry().offset_by(104), maps[1].pc);
        EXPECT_EQ(0u, *maps[0].map);
        EXPECT_EQ(1u, decode_reference_map(maps[1].map).register_mask);
        const void *instructions =
            fixture.platform->last_slab->write_pointer_at(0);
        for(size_t resume: {13u, 26u})
        {
            EXPECT_EQ(0x340000d0u, instruction_at(instructions, resume - 6));
            EXPECT_EQ(0xd63f0200u, instruction_at(instructions, resume - 1));
        }
    }

    TEST(AArch64Execution, LoadsConstF64BitsExactly)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        CodeObject *code_object = context.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 0;
        constexpr std::array values = {
            uint64_t{0x3ff8000000000000}, uint64_t{0x0000000000000000},
            uint64_t{0x8000000000000000}, uint64_t{0x7ff0000000000000},
            uint64_t{0xfff0000000000000}, uint64_t{0x7ff8000000001234}};

        for(uint64_t bits: values)
        {
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine_ssa(session);
            builder.set_bytecode_state_order(BytecodeStateOrder(*code_object));
            Block *entry = builder.emplace_block();
            ConstF64Instruction constant =
                builder.emplace_instruction<ConstF64Instruction>(entry, bits);
            BoxF64Instruction boxed =
                builder.emplace_instruction<BoxF64Instruction>(
                    entry, F64Ref(constant));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(boxed));
            ControlFlowGraph *graph = builder.finalize();

            auto constraints_result =
                make_aarch64_allocation_constraints(*graph);
            ASSERT_TRUE(constraints_result);
            const AllocationConstraints &constraints =
                constraints_result.value();
            Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
                regalloc::allocate_and_materialize(session, *graph,
                                                   constraints);
            ASSERT_TRUE(allocation);
            const auto &output = allocation.value();
            const auto &assignments = output.assignments;

            CodeCache cache;
            auto emission = emit_aarch64_from_cfg(*output.graph, assignments,
                                                  cache, stub_targets(context));
            ASSERT_TRUE(emission);
            PublishedCode code = std::move(emission).value();

            if(bits == uint64_t{0x3ff8000000000000})
            {
                EXPECT_TRUE(code.constant_pool().empty());
                const void *instructions =
                    reinterpret_cast<const void *>(code.entry().bits());
                EXPECT_EQ(0x1e6f1000u, instruction_at(instructions, 2));
            }
            else if(bits == uint64_t{0x0000000000000000})
            {
                EXPECT_TRUE(code.constant_pool().empty());
                const void *instructions =
                    reinterpret_cast<const void *>(code.entry().bits());
                EXPECT_EQ(0x2f00e400u, instruction_at(instructions, 2));
            }
            else if(bits == uint64_t{0x8000000000000000})
            {
                uint64_t pool_bits;
                ASSERT_EQ(sizeof(pool_bits), code.constant_pool().size());
                std::memcpy(&pool_bits, code.constant_pool().data(),
                            sizeof(pool_bits));
                EXPECT_EQ(bits, pool_bits);
            }

            Value result;
            result.as.integer = static_cast<int64_t>(
                execute_published_jit(code, {}, context.thread()));
            StackRoot<Value> owned_result(context.thread(), result);
            ASSERT_TRUE(has_native_layout<Float>(owned_result.raw_value()));
            EXPECT_EQ(bits,
                      std::bit_cast<uint64_t>(
                          owned_result.raw_value().get_ptr<Float>()->value()));
            EXPECT_FALSE(context.thread()->has_pending_exception());
        }
    }

    TEST(AArch64Execution, FusesF64ComparisonWithBranch)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        Block *if_true = builder.emplace_block();
        Block *if_false = builder.emplace_block();
        ParameterF64Instruction lhs =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterF64Instruction rhs =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        LessF64Instruction comparison =
            builder.emplace_instruction<LessF64Instruction>(entry, F64Ref(lhs),
                                                            F64Ref(rhs));
        BlockEdge *true_edge = builder.make_block_edge(entry, if_true);
        BlockEdge *false_edge = builder.make_block_edge(entry, if_false);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(comparison), true_edge, false_edge);
        ConstInstruction true_result =
            builder.emplace_instruction<ConstInstruction>(if_true,
                                                          Value::True());
        builder.emplace_instruction<BareReturnInstruction>(
            if_true, TaggedValueRef(true_result));
        ConstInstruction false_result =
            builder.emplace_instruction<ConstInstruction>(if_false,
                                                          Value::False());
        builder.emplace_instruction<BareReturnInstruction>(
            if_false, TaggedValueRef(false_result));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(lhs.id(), PhysicalLocation::reg(v0));
        occurrences.assign_result(rhs.id(), PhysicalLocation::reg(v1));
        occurrences.assign_result(true_result.id(), PhysicalLocation::reg(x0));
        occurrences.assign_result(false_result.id(), PhysicalLocation::reg(x0));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph);

        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();
        using Function = uint64_t (*)(double, double);
        Function function = reinterpret_cast<Function>(code.entry().bits());
        EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer),
                  function(2.0, 3.0));
        EXPECT_EQ(static_cast<uint64_t>(Value::False().as.integer),
                  function(std::numeric_limits<double>::quiet_NaN(), 3.0));
    }

    TEST(AArch64Execution, BranchesOnInlineTruthinessInReversePostorder)
    {
        enum class Fallthrough
        {
            TrueArm,
            FalseArm,
            Neither
        };
        for(Fallthrough fallthrough:
            {Fallthrough::TrueArm, Fallthrough::FalseArm, Fallthrough::Neither})
        {
            SCOPED_TRACE(static_cast<int>(fallthrough));
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            Block *entry = builder.emplace_block();
            Block *if_true = builder.emplace_block();
            Block *if_false = builder.emplace_block();
            Block *test = builder.emplace_block();
            auto input = builder.emplace_parameter<ParameterInstruction>(entry);
            auto bypass =
                builder.emplace_parameter<ParameterInstruction>(entry);
            auto condition =
                builder.emplace_parameter<ParameterInstruction>(test);

            HandAssignedLocations locations;
            // DFS visits the bypass first. Only targets not reached by
            // that path can fall through from the block under test.
            Block *other =
                fallthrough == Fallthrough::TrueArm ? if_false : if_true;
            if(fallthrough == Fallthrough::Neither)
            {
                other = builder.emplace_block();
                auto constant = builder.emplace_instruction<ConstInstruction>(
                    other, Value::True());
                locations.assign_result(constant.id(),
                                        PhysicalLocation::reg(x0));
                builder.emplace_instruction<ConditionalBranchInstruction>(
                    other, TaggedValueRef(constant),
                    builder.make_block_edge(other, if_true),
                    builder.make_block_edge(other, if_false));
            }
            std::array args{ProgramValueRef(input)};
            builder.emplace_instruction<ConditionalBranchInstruction>(
                entry, TaggedValueRef(bypass),
                builder.make_block_edge(entry, other),
                builder.make_block_edge(entry, test, args));
            builder.emplace_instruction<ConditionalBranchInstruction>(
                test, TaggedValueRef(condition),
                builder.make_block_edge(test, if_true),
                builder.make_block_edge(test, if_false));
            auto true_result = builder.emplace_instruction<ConstInstruction>(
                if_true, Value::True());
            builder.emplace_instruction<BareReturnInstruction>(
                if_true, TaggedValueRef(true_result));
            auto false_result = builder.emplace_instruction<ConstInstruction>(
                if_false, Value::False());
            builder.emplace_instruction<BareReturnInstruction>(
                if_false, TaggedValueRef(false_result));
            ControlFlowGraph *graph = builder.finalize();
            const std::vector<const Block *> layout =
                ordered_blocks(*graph, BlockOrder::Forward);
            ASSERT_EQ(test, layout[1]);
            ASSERT_EQ(fallthrough == Fallthrough::TrueArm,
                      layout[2] == if_true);
            ASSERT_EQ(fallthrough == Fallthrough::FalseArm,
                      layout[2] == if_false);

            locations.assign_result(input.id(), PhysicalLocation::reg(x0));
            locations.assign_result(bypass.id(), PhysicalLocation::reg(x1));
            locations.assign_result(condition.id(), PhysicalLocation::reg(x0));
            locations.assign_result(true_result.id(),
                                    PhysicalLocation::reg(x0));
            locations.assign_result(false_result.id(),
                                    PhysicalLocation::reg(x0));

            const EffectiveAssignments assigned =
                std::move(locations).finish(*graph);
            CodeCache cache;
            Result<PublishedCode, JitCodeError> emission =
                emit_aarch64_from_cfg(*graph, assigned, cache,
                                      no_runtime_targets());
            ASSERT_TRUE(emission);
            const PublishedCode &code = emission.value();
            EXPECT_EQ(fallthrough == Fallthrough::Neither ? 1u : 0u,
                      unconditional_branch_count(code));
            auto execute = [&](Value value) {
                return execute_published_jit(
                    code, {static_cast<uint64_t>(value.as.integer),
                           static_cast<uint64_t>(Value::False().as.integer)});
            };
            for(Value value:
                {Value::None(), Value::False(), Value::from_smi(0)})
                EXPECT_EQ(static_cast<uint64_t>(Value::False().as.integer),
                          execute(value));
            for(Value value:
                {Value::True(), Value::Ellipsis(), Value::from_smi(42)})
                EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer),
                          execute(value));
        }
    }

    TEST(AArch64Execution, MachineFallsThroughBothSidesOfCopyHelper)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        builder.emplace_parameter<ParameterInstruction>(entry);
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{ProgramValueRef(value)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, target, args));
        auto result = builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        // Force x1 -> x0 on the edge instead of before the return.
        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &platform = constraints_result.value();
        std::vector<InstructionAllocationConstraints> overrides =
            platform.instruction_overrides();
        overrides.emplace_back(
            result, std::vector<ProgramValueUseConstraint>{},
            ResultConstraint{
                AccessTiming::Late,
                LocationRequirement::fixed(PhysicalLocation::reg(x0))});
        AllocationConstraints constraints(platform.target(),
                                          std::move(overrides));
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        const std::vector<Block *> storage = output.graph->blocks();
        ASSERT_EQ(3u, storage.size());
        ASSERT_EQ(InstructionKind::RegisterMove,
                  storage[2]->instruction_at(0).kind());
        EXPECT_EQ(
            (std::vector<const Block *>{storage[0], storage[2], storage[1]}),
            ordered_blocks(*output.graph, BlockOrder::Forward));
        CodeCache cache;
        Result<PublishedCode, JitCodeError> emission = emit_aarch64_from_cfg(
            *output.graph, assignments, cache, no_runtime_targets());
        ASSERT_TRUE(emission);
        const PublishedCode &code = emission.value();
        EXPECT_EQ(storage, output.graph->blocks());
        EXPECT_EQ(0u, unconditional_branch_count(code));
        EXPECT_EQ(2u * sizeof(uint32_t), code.encoded_code_size());
        EXPECT_EQ(42u, execute_published_jit(code, {17, 42}));
    }

    TEST(AArch64Execution, PreservesLoopBackedgeAndExceptionEntryInLayout)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        Block *handler = builder.emplace_block();
        Block *body = builder.emplace_block();
        Block *header = builder.emplace_block();
        Block *exit = builder.emplace_block();
        builder.register_exception_entry_block(handler);
        auto input = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array initial{ProgramValueRef(input)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, header, initial));
        auto condition =
            builder.emplace_parameter<ParameterInstruction>(header);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            header, TaggedValueRef(condition),
            builder.make_block_edge(header, body),
            builder.make_block_edge(header, exit));
        auto stop =
            builder.emplace_instruction<ConstInstruction>(body, Value::False());
        std::array next{ProgramValueRef(stop)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            body, builder.make_block_edge(body, header, next));
        auto result =
            builder.emplace_instruction<ConstInstruction>(exit, Value::True());
        builder.emplace_instruction<BareReturnInstruction>(
            exit, TaggedValueRef(result));
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            handler, builder.make_block_edge(handler, exit));
        ControlFlowGraph *graph = builder.finalize();
        ASSERT_EQ(
            (std::vector<const Block *>{entry, header, exit, body, handler}),
            ordered_blocks(*graph, BlockOrder::Forward));
        const EffectiveAssignments locations =
            assign_program_values_to_x0(*graph).finish(*graph);
        CodeCache cache;
        Result<PublishedCode, JitCodeError> emission = emit_aarch64_from_cfg(
            *graph, locations, cache, no_runtime_targets());
        ASSERT_TRUE(emission);
        const PublishedCode &code = emission.value();
        // Both the loop body and the exception entry jump backwards.
        ASSERT_EQ(2u, unconditional_branch_count(code));
        const void *instructions =
            reinterpret_cast<const void *>(code.entry().bits());
        size_t words = code.encoded_code_size() / sizeof(uint32_t);
        auto expect_jump = [&](size_t from, size_t to) {
            // B encodes a signed 26-bit offset in instruction words.
            uint32_t offset = static_cast<uint32_t>(to - from) & 0x03ffffffu;
            EXPECT_EQ(0x14000000u | offset, instruction_at(instructions, from));
        };
        expect_jump(words - 2, 0);
        expect_jump(words - 1, first_conditional_branch_index(code) + 1);
        EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer),
                  execute_published_jit(
                      code, {static_cast<uint64_t>(Value::True().as.integer)}));
    }

    TEST(AArch64Execution, ExitSplitOverwritesConditionOnlyAfterBranch)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        auto condition = builder.emplace_parameter<ParameterInstruction>(entry);
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array yes{ProgramValueRef(a), ProgramValueRef(a)};
        std::array no{ProgramValueRef(a), ProgramValueRef(b)};
        BlockEdge *taken = builder.make_block_edge(entry, target, yes);
        BlockEdge *other = builder.make_block_edge(entry, target, no);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition), taken, other);
        auto left = builder.emplace_parameter<ParameterInstruction>(target);
        auto right = builder.emplace_parameter<ParameterInstruction>(target);
        auto both = builder.emplace_instruction<AndSMIInstruction>(
            target, TaggedValueRef(left), TaggedValueRef(right));
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(both));
        ControlFlowGraph *graph = builder.finalize();

        // x0 holds the condition until the branch. Both arms then need a
        // in x0. Only the false arm replaces a in x1 with b from x2.
        const auto r0 = PhysicalLocation::reg(x0);
        const auto r1 = PhysicalLocation::reg(x1);
        regalloc::RegisterTransferPlan plan;
        plan.splits[4] = {{AllocationType::GPR64Tagged, r1, r0}};
        plan.edges[other->id()] = {
            {AllocationType::GPR64Tagged, PhysicalLocation::reg(x2), r1}};
        const auto schedule =
            RegisterTransferSchedule::attach_transfers(*graph, std::move(plan));
        ASSERT_FALSE(schedule.exit(entry->id()).empty());
        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &platform = constraints_result.value();
        auto [machine, overlay] =
            materialize_cfg(session, *graph, schedule,
                            platform.target().materialization_scratch(),
                            FrameLayout(0, 0, 0), {});
        using A = regalloc::OccurrenceAnchor;
        EffectiveAssignments locations({{A::operand(branch.id(), 0), r0},
                                        {A::operand(both.id(), 0), r0},
                                        {A::operand(both.id(), 1), r1},
                                        {A::result(both.id()), r0},
                                        {A::operand(ret.id(), 0), r0}},
                                       std::move(overlay),
                                       FrameLayout(0, 0, 0));
        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*machine, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        auto run = [&](Value flag) {
            return execute_published_jit(
                emission.value(),
                {static_cast<uint64_t>(flag.as.integer),
                 static_cast<uint64_t>(Value::from_smi(7).as.integer),
                 static_cast<uint64_t>(Value::from_smi(10).as.integer)});
        };
        EXPECT_EQ(static_cast<uint64_t>(Value::from_smi(7).as.integer),
                  run(Value::True()));
        EXPECT_EQ(static_cast<uint64_t>(Value::from_smi(2).as.integer),
                  run(Value::False()));
    }

    TEST(AArch64Execution, DuplicatesDifferentInputsOnArmsWithSharedTarget)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        auto condition = builder.emplace_parameter<ParameterInstruction>(entry);
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array yes{ProgramValueRef(a), ProgramValueRef(a)};
        std::array no{ProgramValueRef(b), ProgramValueRef(b)};
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition),
            builder.make_block_edge(entry, target, yes),
            builder.make_block_edge(entry, target, no));
        auto left = builder.emplace_parameter<ParameterInstruction>(target);
        auto right = builder.emplace_parameter<ParameterInstruction>(target);
        auto both = builder.emplace_instruction<AndSMIInstruction>(
            target, TaggedValueRef(left), TaggedValueRef(right));
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(both));
        ControlFlowGraph *graph = builder.finalize();

        // Each arm keeps one input in place and copies it over the other.
        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &platform = constraints_result.value();
        std::vector<InstructionAllocationConstraints> overrides =
            platform.instruction_overrides();
        auto pin = [&](Instruction parameter, PhysicalRegister reg) {
            overrides.emplace_back(
                parameter, std::vector<ProgramValueUseConstraint>{},
                ResultConstraint{
                    AccessTiming::Late,
                    LocationRequirement::fixed(PhysicalLocation::reg(reg))});
        };
        pin(left, x1);
        pin(right, x2);
        AllocationConstraints constraints(platform.target(),
                                          std::move(overrides));
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        EXPECT_EQ(ResolvedLocation::reg(x1), assignments.input(both, 0));
        EXPECT_EQ(ResolvedLocation::reg(x2), assignments.input(both, 1));
        CodeCache cache;
        Result<PublishedCode, JitCodeError> emission = emit_aarch64_from_cfg(
            *output.graph, assignments, cache, no_runtime_targets());
        ASSERT_TRUE(emission);
        // The inputs have disjoint bits. A missing copy makes the AND zero.
        auto run = [&](Value flag) {
            return execute_published_jit(
                emission.value(),
                {static_cast<uint64_t>(flag.as.integer),
                 static_cast<uint64_t>(Value::from_smi(5).as.integer),
                 static_cast<uint64_t>(Value::from_smi(10).as.integer)});
        };
        EXPECT_EQ(static_cast<uint64_t>(Value::from_smi(5).as.integer),
                  run(Value::True()));
        EXPECT_EQ(static_cast<uint64_t>(Value::from_smi(10).as.integer),
                  run(Value::False()));
    }

    TEST(AArch64Execution, EmitsAllocationCreatedEdgeTransferBlock)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        ParameterInstruction input =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(input)};
        BlockEdge *edge = builder.make_block_edge(entry, target, arguments);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        ParameterInstruction target_input =
            builder.emplace_parameter<ParameterInstruction>(target);
        MovInstruction result = builder.emplace_instruction<MovInstruction>(
            target, TaggedValueRef(target_input));
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                target, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        constexpr PhysicalRegister x16(RegisterClass::GPR, 16);
        constexpr PhysicalRegister x17(RegisterClass::GPR, 17);
        constexpr std::array registers = {x0, x1};
        constexpr ScratchPair scratch{x16, x17};
        constexpr ScratchPair simd_scratch{{RegisterClass::SIMD, 30},
                                           {RegisterClass::SIMD, 31}};
        auto fixed = [](PhysicalRegister reg) {
            return LocationRequirement::fixed(PhysicalLocation::reg(reg));
        };
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(input, std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(target_input,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x1)});
        overrides.emplace_back(result, std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        AllocationConstraints constraints(
            {{RegisterClass::GPR, registers, scratch},
             {RegisterClass::SIMD, {}, simd_scratch}},
            std::move(overrides));

        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        ASSERT_EQ(3u, output.graph->blocks().size());
        const Block *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(1u, rebuilt->block_successor_edges().size());
        const Block *helper = rebuilt->block_successor_edges()[0]->target();
        ASSERT_EQ(2u, helper->instructions().size());
        ASSERT_EQ(InstructionKind::RegisterMove,
                  helper->instruction_at(0).kind());
        RegisterMoveInstruction move =
            helper->instruction_at(0).as<RegisterMoveInstruction>();
        EXPECT_EQ(x1, move.destination());
        EXPECT_EQ(x0, move.source());

        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*output.graph, assignments, cache,
                                              no_runtime_targets());

        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();
        constexpr uint64_t input_bits = 0x123456789abcdef0;
        EXPECT_EQ(input_bits, execute_published_jit(code, {input_bits}));
    }

    TEST(AArch64Execution, SideExitReleasesOversizedSpillArea)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def inner(x): return x\n"
                               L"def outer(x, y): return inner(x)\n");
        ThreadState *thread = fixture.thread();
        CodeObject *outer = fixture.code_object(L"outer");
        constexpr int32_t spill_slots = 32;
        constexpr int32_t offset = -spill_slots * int32_t(sizeof(Value));
        ASSERT_GT(spill_slots, FrameAboveFpSlots +
                                   outer->get_padded_n_parameters() +
                                   outer->get_interpreter_below_fp_slots());

        // Force a live source below the recovered frame without depending on
        // the register allocator's spill heuristics.
        CompilationSession session{*thread};
        auto builder = GraphBuilder::machine(session, {});
        BytecodeStateOrder order(*outer);
        builder.set_bytecode_state_order(order);
        Block *entry = builder.emplace_block();
        auto arg = builder.emplace_parameter<ParameterInstruction>(entry);
        auto second = builder.emplace_parameter<ParameterInstruction>(entry);
        auto fp = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        auto lr = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_instruction<RegisterStoreStackInstruction>(
            entry, StackOffset(offset), x0);
        // Keep the accumulator live in x21 until the thunk saves it.
        constexpr PhysicalRegister x21(RegisterClass::GPR, 21);
        builder.emplace_instruction<RegisterMoveInstruction>(entry, x21, x1);
        // Replace the register copy with the function so only the spill
        // can supply the argument on exit.
        builder.emplace_instruction<RegisterMoveInstruction>(
            entry, x0, PhysicalRegister(RegisterClass::GPR, 20));

        auto value = builder.make_instruction<ParameterInstruction>();
        auto accumulator = builder.make_instruction<ParameterInstruction>();
        auto caller = builder.make_instruction<ParameterPointerInstruction>();
        auto link = builder.make_instruction<ParameterPointerInstruction>();
        std::vector<ProgramValueRef> state(order.size(),
                                           ProgramValueRef(value));
        state[BytecodeStateOrder::AccumulatorPosition] =
            ProgramValueRef(accumulator);
        state[order.position_for_frame_offset(parameter_register(1))] =
            ProgramValueRef(accumulator);
        state[order.position_for_frame_offset(FrameHeaderPreviousFpOffset)] =
            ProgramValueRef(caller);
        state[order.position_for_frame_offset(
            FrameHeaderCompiledReturnPcOffset)] = ProgramValueRef(link);
        auto empty = builder.make_instruction<NotPresentInstruction>();
        state.resize(order.snapshot_size(), ProgramValueRef(empty));
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            state, bytecode_length(Bytecode::Enter));
        auto region = builder.make_side_exit_region(
            std::array{value.id(), caller.id(), link.id(), accumulator.id()},
            std::array{empty.id(), exit.id()});
        auto resume = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(
            entry,
            std::array{ProgramValueRef(arg), ProgramValueRef(fp),
                       ProgramValueRef(lr), ProgramValueRef(second)},
            region->id());
        auto *graph = builder.finalize();

        HandAssignedLocations locations;
        locations.assign_result(arg.id(), PhysicalLocation::reg(x0));
        locations.assign_result(second.id(), PhysicalLocation::reg(x1));
        locations.assign_input(resume,
                               resume.side_exit_arguments_operand_index + 3,
                               PhysicalLocation::reg(x21));
        locations.assign_result(
            fp.id(), PhysicalLocation::stack(
                         StackLocation(StackLocationKind::FrameHeader, 0)));
        locations.assign_result(
            lr.id(), PhysicalLocation::stack(StackLocation(
                         StackLocationKind::FrameHeader, sizeof(Value))));
        locations.assign_input(resume, resume.side_exit_arguments_operand_index,
                               PhysicalLocation::stack(StackLocation(
                                   StackLocationKind::SpillSlot, offset)));
        auto assignments =
            std::move(locations).finish(*graph, FrameLayout(0, spill_slots, 0));
        auto emission = emit_aarch64_from_cfg(
            *graph, assignments, thread->code_cache(),
            side_exit_targets(aarch64_jit_side_exit_target()));
        ASSERT_TRUE(emission);
        PublishedCode compiled = std::move(emission).value();
        const auto *header = reinterpret_cast<const TransitionInstruction *>(
            compiled.constant_pool().data());
        EXPECT_EQ(4u, header->fp_delta_slots());
        EXPECT_EQ(spill_slots, header->recovery_frame_slots());
        outer->publish_jit_code(thread->make_internal_raw<JitCodeObject>(
            thread->get_machine(), outer, compiled.code(),
            select_aarch64_interpreter_tail_jit_entry_thunk(2),
            compiled.constant_pool(), compiled.tagged_value_count(),
            compiled.encoded_code_size(), compiled.frame_layout(),
            compiled.take_reference_maps()));

        // The next call must start at the interpreter's low address. A check
        // after outer returns would miss a stale SP repaired by its epilogue.
        struct Observation
        {
            CodeObject *outer;
            CodeObject *inner;
            Value *recovered = nullptr;
            bool called = false;
        } observation{outer, fixture.code_object(L"inner")};
        auto *vm = thread->get_machine();
        vm->set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *, Value accumulator, Value *fp,
               CodeObject *code, uint32_t pc, const PublishedFrameState &) {
                auto &seen = *static_cast<Observation *>(opaque);
                if(pc != bytecode_length(Bytecode::Enter))
                    return;
                if(code == seen.outer)
                {
                    EXPECT_EQ(Value::from_smi(73), accumulator);
                    seen.recovered = fp;
                }
                if(code == seen.inner)
                {
                    ASSERT_NE(nullptr, seen.recovered);
                    Value *low =
                        seen.outer->interpreter_frame_low(seen.recovered);
                    EXPECT_EQ(seen.inner->interpreter_frame_pointer(low), fp);
                    seen.called = true;
                }
            },
            &observation);
        vm->start_forcing_safepoints(SafepointAction::ExplicitFullCollection);
        EXPECT_EQ(
            Value::from_smi(42),
            fixture.call(L"outer", Value::from_smi(42), Value::from_smi(73)));
        vm->stop_forcing_safepoints();
        vm->set_safepoint_callback_for_testing(nullptr, nullptr);
        EXPECT_TRUE(observation.called);
    }

    TEST(AArch64Execution, ExecutesInlineTagGuardWithColdSideExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;
        BytecodeStateOrder state_order(*code_object);

        auto execute_guard = [&](TaggedValueClass expected_class, Value input) {
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            builder.set_bytecode_state_order(state_order);
            Block *entry = builder.emplace_block();
            ParameterInstruction parameter =
                builder.emplace_parameter<ParameterInstruction>(entry);
            std::array<ProgramValueRef, 1> inputs = {
                ProgramValueRef(parameter)};
            SideExitRegionId side_exit_region = make_single_value_exit(
                builder, state_order, BytecodePCOffset{13});
            InlineTagGuardWithSideExitInstruction guard =
                builder
                    .emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                        entry, TaggedValueRef(parameter), inputs,
                        expected_class, side_exit_region);
            MovInstruction move = builder.emplace_instruction<MovInstruction>(
                entry, TaggedValueRef(guard));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(move));
            ControlFlowGraph *graph = builder.finalize();

            HandAssignedLocations occurrences;
            occurrences.assign_result(parameter.id(),
                                      PhysicalLocation::reg(x0));
            occurrences.assign_result(guard.id(), PhysicalLocation::reg(x0));
            occurrences.assign_result(move.id(), PhysicalLocation::reg(x0));
            const EffectiveAssignments locations =
                std::move(occurrences).finish(*graph);

            CodeCache cache;
            MachineAddress side_exit_thunk =
                cl::detail::MachineAddressAccess::from_pointer(
                    reinterpret_cast<const void *>(&cl_test_guard_exit));
            auto emission = emit_aarch64_from_cfg(
                *graph, locations, cache, side_exit_targets(side_exit_thunk));
            EXPECT_TRUE(emission);
            PublishedCode code = std::move(emission).value();

            return execute_published_jit(
                code, {static_cast<uint64_t>(input.as.integer)});
        };

        Value smi = Value::from_smi(42);
        Value pointer = Value::from_oop(code_object);
        EXPECT_EQ(static_cast<uint64_t>(smi.as.integer),
                  execute_guard(TaggedValueClass::any_inline(), smi));
        EXPECT_EQ(static_cast<uint64_t>(Value::None().as.integer),
                  execute_guard(TaggedValueClass::any_inline(), Value::None()));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_guard(TaggedValueClass::any_inline(), pointer));
        EXPECT_EQ(static_cast<uint64_t>(smi.as.integer),
                  execute_guard(TaggedValueClass::smi(), smi));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_guard(TaggedValueClass::smi(), Value::True()));
        EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer),
                  execute_guard(TaggedValueClass::boolean(), Value::True()));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_guard(TaggedValueClass::boolean(), smi));
        EXPECT_EQ(static_cast<uint64_t>(smi.as.integer),
                  execute_guard(TaggedValueClass::smi_or_boolean(), smi));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::True().as.integer),
            execute_guard(TaggedValueClass::smi_or_boolean(), Value::True()));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_guard(TaggedValueClass::smi_or_boolean(), Value::None()));
        EXPECT_EQ(static_cast<uint64_t>(pointer.as.integer),
                  execute_guard(TaggedValueClass::pointer(), pointer));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_guard(TaggedValueClass::pointer(), smi));
    }

    TEST(AArch64Execution, ExecutesShapeGuardVariantsWithColdSideExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;
        BytecodeStateOrder state_order(*code_object);
        TValue<String> matching =
            vm.vm().get_or_create_interned_string_value(L"matching");

        auto execute_guard = [&](ShapeGuardWithSideExitSubkind subkind,
                                 Value input) {
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            builder.set_bytecode_state_order(state_order);
            Block *entry = builder.emplace_block();
            ParameterInstruction parameter =
                builder.emplace_parameter<ParameterInstruction>(entry);
            std::array<ProgramValueRef, 1> inputs = {
                ProgramValueRef(parameter)};
            SideExitRegionId side_exit_region = make_single_value_exit(
                builder, state_order, BytecodePCOffset{13});
            ShapeGuardWithSideExitInstruction guard =
                builder.emplace_instruction<ShapeGuardWithSideExitInstruction>(
                    entry, subkind, TaggedValueRef(parameter), inputs,
                    matching.extract()->get_shape(), side_exit_region);
            MovInstruction move = builder.emplace_instruction<MovInstruction>(
                entry, TaggedValueRef(guard));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(move));
            ControlFlowGraph *graph = builder.finalize();

            HandAssignedLocations occurrences;
            occurrences.assign_result(parameter.id(),
                                      PhysicalLocation::reg(x0));
            occurrences.assign_result(guard.id(), PhysicalLocation::reg(x0));
            occurrences.assign_result(move.id(), PhysicalLocation::reg(x0));
            const EffectiveAssignments locations =
                std::move(occurrences).finish(*graph);

            CodeCache cache;
            MachineAddress side_exit_thunk =
                cl::detail::MachineAddressAccess::from_pointer(
                    reinterpret_cast<const void *>(&cl_test_guard_exit));
            auto emission = emit_aarch64_from_cfg(
                *graph, locations, cache, side_exit_targets(side_exit_thunk));
            EXPECT_TRUE(emission);
            PublishedCode code = std::move(emission).value();
            return execute_published_jit(
                code, {static_cast<uint64_t>(input.as.integer)});
        };

        EXPECT_EQ(
            static_cast<uint64_t>(matching.raw_value().as.integer),
            execute_guard(
                ShapeGuardWithSideExitSubkind::PointerAndShapeGuardWithSideExit,
                matching.raw_value()));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_guard(
                ShapeGuardWithSideExitSubkind::PointerAndShapeGuardWithSideExit,
                Value::from_oop(code_object)));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_guard(
                ShapeGuardWithSideExitSubkind::PointerAndShapeGuardWithSideExit,
                Value::from_smi(42)));
        EXPECT_EQ(static_cast<uint64_t>(matching.raw_value().as.integer),
                  execute_guard(
                      ShapeGuardWithSideExitSubkind::ShapeOnlyGuardWithSideExit,
                      matching.raw_value()));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_guard(
                      ShapeGuardWithSideExitSubkind::ShapeOnlyGuardWithSideExit,
                      Value::from_oop(code_object)));
    }

    TEST(AArch64Execution, ExecutesValidityCellGuardWithColdSideExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;
        BytecodeStateOrder state_order(*code_object);
        ValidityCell *validity = vm.thread()->make_internal_raw<ValidityCell>(
            ValidityCellDependencyMutability::Mutable);

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> inputs = {ProgramValueRef(parameter)};
        SideExitRegionId side_exit_region =
            make_single_value_exit(builder, state_order, BytecodePCOffset{13});
        ValidityCellGuardWithSideExitInstruction guard =
            builder
                .emplace_instruction<ValidityCellGuardWithSideExitInstruction>(
                    entry, TaggedValueRef(parameter), inputs, validity,
                    side_exit_region);
        MovInstruction move = builder.emplace_instruction<MovInstruction>(
            entry, TaggedValueRef(guard));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(parameter.id(), PhysicalLocation::reg(x0));
        occurrences.assign_result(guard.id(), PhysicalLocation::reg(x0));
        occurrences.assign_result(move.id(), PhysicalLocation::reg(x0));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph);

        CodeCache cache;
        MachineAddress side_exit_thunk =
            cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&cl_test_guard_exit));
        auto emission = emit_aarch64_from_cfg(
            *graph, locations, cache, side_exit_targets(side_exit_thunk));
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();
        Value input = Value::from_smi(42);

        EXPECT_EQ(static_cast<uint64_t>(input.as.integer),
                  execute_published_jit(
                      code, {static_cast<uint64_t>(input.as.integer)}));
        validity->invalidate();
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_published_jit(
                      code, {static_cast<uint64_t>(input.as.integer)}));
    }

    TEST(AArch64Execution, CombinesAdjacentInlineTagGuardsWithSameSideExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 2;
        BytecodeStateOrder state_order(*code_object);
        CodeCache cache;

        auto make_guarded_function = [&](TaggedValueClass expected_class) {
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            builder.set_bytecode_state_order(state_order);
            Block *entry = builder.emplace_block();
            ParameterInstruction lhs =
                builder.emplace_parameter<ParameterInstruction>(entry);
            ParameterInstruction rhs =
                builder.emplace_parameter<ParameterInstruction>(entry);
            std::array<ProgramValueRef, 1> side_exit_arguments = {
                ProgramValueRef(lhs)};
            SideExitRegionId side_exit_region = make_single_value_exit(
                builder, state_order, BytecodePCOffset{19});
            InlineTagGuardWithSideExitInstruction lhs_guard =
                builder
                    .emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                        entry, TaggedValueRef(lhs), side_exit_arguments,
                        expected_class, side_exit_region);
            InlineTagGuardWithSideExitInstruction rhs_guard =
                builder
                    .emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                        entry, TaggedValueRef(rhs), side_exit_arguments,
                        expected_class, side_exit_region);
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(lhs_guard));
            ControlFlowGraph *graph = builder.finalize();

            HandAssignedLocations occurrences;
            occurrences.assign_result(lhs.id(), PhysicalLocation::reg(x0));
            occurrences.assign_result(rhs.id(), PhysicalLocation::reg(x1));
            occurrences.assign_result(lhs_guard.id(),
                                      PhysicalLocation::reg(x0));
            occurrences.assign_result(rhs_guard.id(),
                                      PhysicalLocation::reg(x1));
            const EffectiveAssignments locations =
                std::move(occurrences).finish(*graph);

            MachineAddress side_exit_thunk =
                cl::detail::MachineAddressAccess::from_pointer(
                    reinterpret_cast<const void *>(&cl_test_guard_exit));
            auto emission = emit_aarch64_from_cfg(
                *graph, locations, cache, side_exit_targets(side_exit_thunk));
            EXPECT_TRUE(emission);
            return std::move(emission).value();
        };

        auto execute_pair = [&](TaggedValueClass expected_class, Value lhs,
                                Value rhs) {
            PublishedCode code = make_guarded_function(expected_class);
            size_t conditional_branch_count = 0;
            const void *instructions =
                reinterpret_cast<const void *>(code.entry().bits());
            size_t instruction_count =
                code.encoded_code_size() / sizeof(uint32_t);
            for(size_t index = 0; index < instruction_count; ++index)
            {
                if((instruction_at(instructions, index) & 0xff000010u) ==
                   0x54000000u)
                {
                    ++conditional_branch_count;
                }
            }
            EXPECT_EQ(1u, conditional_branch_count);

            return execute_published_jit(
                code, {static_cast<uint64_t>(lhs.as.integer),
                       static_cast<uint64_t>(rhs.as.integer)});
        };

        Value smi = Value::from_smi(42);
        Value pointer = Value::from_oop(code_object);
        EXPECT_EQ(
            static_cast<uint64_t>(smi.as.integer),
            execute_pair(TaggedValueClass::any_inline(), smi, Value::None()));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_pair(TaggedValueClass::any_inline(), pointer, smi));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_pair(TaggedValueClass::any_inline(), smi, pointer));
        EXPECT_EQ(static_cast<uint64_t>(smi.as.integer),
                  execute_pair(TaggedValueClass::smi(), smi, smi));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_pair(TaggedValueClass::smi(), Value::True(), smi));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_pair(TaggedValueClass::smi(), smi, Value::True()));

        EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer),
                  execute_pair(TaggedValueClass::boolean(), Value::True(),
                               Value::False()));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_pair(TaggedValueClass::boolean(), smi, Value::False()));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_pair(TaggedValueClass::boolean(), Value::False(), smi));

        EXPECT_EQ(static_cast<uint64_t>(smi.as.integer),
                  execute_pair(TaggedValueClass::smi_or_boolean(), smi,
                               Value::True()));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_pair(TaggedValueClass::smi_or_boolean(),
                               Value::None(), smi));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_pair(TaggedValueClass::smi_or_boolean(), smi,
                               Value::None()));
    }

    TEST(AArch64Execution, ExecutesAddSMIWithColdOverflowSideExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 2;
        BytecodeStateOrder state_order(*code_object);

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> inputs = {ProgramValueRef(lhs)};
        SideExitRegionId side_exit_region =
            make_single_value_exit(builder, state_order, BytecodePCOffset{17});
        AddSMIWithSideExitInstruction add =
            builder.emplace_instruction<AddSMIWithSideExitInstruction>(
                entry, TaggedValueRef(lhs), TaggedValueRef(rhs), inputs,
                side_exit_region);
        MovInstruction move = builder.emplace_instruction<MovInstruction>(
            entry, TaggedValueRef(add));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(lhs.id(), PhysicalLocation::reg(x0));
        occurrences.assign_result(rhs.id(), PhysicalLocation::reg(x1));
        occurrences.assign_result(add.id(), PhysicalLocation::reg(x2));
        occurrences.assign_result(move.id(), PhysicalLocation::reg(x0));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph);

        CodeCache cache;
        MachineAddress side_exit_thunk =
            cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&cl_test_guard_exit));
        auto emission = emit_aarch64_from_cfg(
            *graph, locations, cache, side_exit_targets(side_exit_thunk));
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        EXPECT_EQ(
            static_cast<uint64_t>(Value::from_smi(42).as.integer),
            execute_published_jit(
                code, {static_cast<uint64_t>(Value::from_smi(19).as.integer),
                       static_cast<uint64_t>(Value::from_smi(23).as.integer)}));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_published_jit(
                code, {static_cast<uint64_t>(
                           Value::from_smi(value_smi_max).as.integer),
                       static_cast<uint64_t>(Value::from_smi(1).as.integer)}));
    }

    TEST(AArch64Execution, ExecutesSubSMIWithColdOverflowSideExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 2;
        BytecodeStateOrder state_order(*code_object);

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> inputs = {ProgramValueRef(lhs)};
        SideExitRegionId side_exit_region =
            make_single_value_exit(builder, state_order, BytecodePCOffset{17});
        SubSMIWithSideExitInstruction sub =
            builder.emplace_instruction<SubSMIWithSideExitInstruction>(
                entry, TaggedValueRef(lhs), TaggedValueRef(rhs), inputs,
                side_exit_region);
        MovInstruction move = builder.emplace_instruction<MovInstruction>(
            entry, TaggedValueRef(sub));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(lhs.id(), PhysicalLocation::reg(x0));
        occurrences.assign_result(rhs.id(), PhysicalLocation::reg(x1));
        occurrences.assign_result(sub.id(), PhysicalLocation::reg(x2));
        occurrences.assign_result(move.id(), PhysicalLocation::reg(x0));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph);

        CodeCache cache;
        MachineAddress side_exit_thunk =
            cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&cl_test_guard_exit));
        auto emission = emit_aarch64_from_cfg(
            *graph, locations, cache, side_exit_targets(side_exit_thunk));
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        EXPECT_EQ(
            static_cast<uint64_t>(Value::from_smi(19).as.integer),
            execute_published_jit(
                code, {static_cast<uint64_t>(Value::from_smi(42).as.integer),
                       static_cast<uint64_t>(Value::from_smi(23).as.integer)}));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_published_jit(
                code, {static_cast<uint64_t>(
                           Value::from_smi(value_smi_min).as.integer),
                       static_cast<uint64_t>(Value::from_smi(1).as.integer)}));
    }

    TEST(AArch64Execution, ExecutesMulSMIWithColdOverflowSideExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 2;
        BytecodeStateOrder state_order(*code_object);

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> inputs = {ProgramValueRef(lhs)};
        SideExitRegionId side_exit_region =
            make_single_value_exit(builder, state_order, BytecodePCOffset{17});
        MulSMIWithSideExitInstruction multiply =
            builder.emplace_instruction<MulSMIWithSideExitInstruction>(
                entry, TaggedValueRef(lhs), TaggedValueRef(rhs), inputs,
                side_exit_region);
        MovInstruction move = builder.emplace_instruction<MovInstruction>(
            entry, TaggedValueRef(multiply));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(lhs.id(), PhysicalLocation::reg(x0));
        occurrences.assign_result(rhs.id(), PhysicalLocation::reg(x1));
        occurrences.assign_result(multiply.id(), PhysicalLocation::reg(x2));
        occurrences.assign_temporary(multiply.id(), 0,
                                     PhysicalLocation::reg(x3));
        occurrences.assign_result(move.id(), PhysicalLocation::reg(x0));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph);

        CodeCache cache;
        MachineAddress side_exit_thunk =
            cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&cl_test_guard_exit));
        auto emission = emit_aarch64_from_cfg(
            *graph, locations, cache, side_exit_targets(side_exit_thunk));
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        const void *emitted =
            reinterpret_cast<const void *>(code.entry().bits());
        EXPECT_EQ(0x9345fc23u, instruction_at(emitted, 2));
        EXPECT_EQ(0x9b037c02u, instruction_at(emitted, 3));
        EXPECT_EQ(0x9b437c03u, instruction_at(emitted, 4));
        EXPECT_EQ(0xeb82fc7fu, instruction_at(emitted, 5));
        EXPECT_EQ(0x54000001u, instruction_at(emitted, 6) & 0xff00001fu);

        EXPECT_EQ(
            static_cast<uint64_t>(Value::from_smi(-42).as.integer),
            execute_published_jit(
                code, {static_cast<uint64_t>(Value::from_smi(-7).as.integer),
                       static_cast<uint64_t>(Value::from_smi(6).as.integer)}));
        EXPECT_EQ(
            static_cast<uint64_t>(Value::Ellipsis().as.integer),
            execute_published_jit(
                code, {static_cast<uint64_t>(
                           Value::from_smi(value_smi_max).as.integer),
                       static_cast<uint64_t>(Value::from_smi(2).as.integer)}));
    }

    TEST(AArch64Execution, PublishedAugmentedArithmeticResumesInPlaceDispatch)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class Operand:
    def __iadd__(self, other):
        return other + 100
    def __add__(self, other):
        raise AssertionError("ordinary addition after augmented JIT exit")
    def __ixor__(self, other):
        return other + 200
    def __xor__(self, other):
        raise AssertionError("ordinary xor after augmented JIT exit")
def make_operand():
    return Operand()
def augmented(a, b):
    a += b
    return a
def augmented_immediate(a):
    a += 3
    return a
def augmented_xor(a, b):
    a ^= b
    return a
def augmented_xor_immediate(a):
    a ^= 3
    return a
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name: {L"augmented", L"augmented_immediate",
                                  L"augmented_xor", L"augmented_xor_immediate"})
        {
            SCOPED_TRACE(name);
            ASSERT_TRUE(fixture.jit_compile(name));
            ASSERT_TRUE(fixture.is_jit_compiled(name));
        }
        EXPECT_EQ(Value::from_smi(22),
                  fixture.call(L"augmented", Value::from_smi(19),
                               Value::from_smi(3)));
        EXPECT_EQ(Value::from_smi(22),
                  fixture.call(L"augmented_immediate", Value::from_smi(19)));
        EXPECT_EQ(Value::from_smi(16),
                  fixture.call(L"augmented_xor", Value::from_smi(19),
                               Value::from_smi(3)));
        EXPECT_EQ(Value::from_smi(16), fixture.call(L"augmented_xor_immediate",
                                                    Value::from_smi(19)));
        StackRoot<Value> operand(fixture.thread(),
                                 fixture.call(L"make_operand"));
        ASSERT_FALSE(operand.value().is_exception_marker());
        fixture.thread()->get_machine()->start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_EQ(
            Value::from_smi(103),
            fixture.call(L"augmented", operand.value(), Value::from_smi(3)));
        EXPECT_EQ(Value::from_smi(103),
                  fixture.call(L"augmented_immediate", operand.value()));
        EXPECT_EQ(Value::from_smi(205),
                  fixture.call(L"augmented_xor", operand.value(),
                               Value::from_smi(5)));
        EXPECT_EQ(Value::from_smi(203),
                  fixture.call(L"augmented_xor_immediate", operand.value()));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, CompilesPythonIdentityFunction)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def identity(value):\n"
                               L"    copy = value\n"
                               L"    return copy\n");
        ASSERT_TRUE(fixture.jit_compile(L"identity"));

        const Value inputs[] = {Value::None(), Value::True(),
                                Value::from_smi(42)};
        for(Value input: inputs)
        {
            EXPECT_EQ(input, fixture.call(L"identity", input));
        }
    }

    TEST(AArch64Execution, PendingSafepointAllowsPublishedEntry)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def target(value): return value\n"
                               L"def caller(): return target(42)\n");
        // Warm the positional cache while the target is still interpreted.
        ASSERT_EQ(Value::from_smi(42), fixture.call(L"caller"));
        const auto &caches =
            fixture.code_object(L"caller")->inline_caches.function_call_caches;
        ASSERT_EQ(1u, caches.size());
        AdaptationEntry entry = caches.front().adaptation_entry;
        ASSERT_NE(nullptr, entry);
        ASSERT_TRUE(fixture.jit_compile(L"target"));
        ASSERT_TRUE(fixture.is_jit_compiled(L"target"));

        fixture.thread()->get_machine()->start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        fixture.thread()->set_trace_interpreter_instructions(true);
        testing::internal::CaptureStderr();
        Value result = fixture.call(L"caller");
        std::string trace = testing::internal::GetCapturedStderr();
        fixture.thread()->set_trace_interpreter_instructions(false);
        fixture.thread()->get_machine()->stop_forcing_safepoints();
        fixture.thread()->get_machine()->clear_safepoint_request();

        EXPECT_EQ(entry, caches.front().adaptation_entry);
        EXPECT_NE(std::string::npos, trace.find(">>> enter caller\n")) << trace;
        EXPECT_EQ(Value::from_smi(42), result);
        EXPECT_EQ(std::string::npos, trace.find(">>> enter target\n")) << trace;
    }

    TEST(AArch64Execution, EnterPollSeesInitializedFrameAndTieringDecision)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def target(value):\n"
                               L"    local = value\n"
                               L"    return local\n");
        struct Observation
        {
            CodeObject *target;
            bool observed = false;
        } observation{fixture.code_object(L"target")};
        observation.target->jit_tiering_budget = 1;
        ThreadState *thread = fixture.thread();
        VirtualMachine *vm = thread->get_machine();
        vm->set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *, Value accumulator, Value *fp,
               CodeObject *current, uint32_t pc_offset,
               const PublishedFrameState &) {
                auto &state = *static_cast<Observation *>(opaque);
                if(current != state.target || state.observed)
                    return;
                state.observed = true;
                EXPECT_EQ(bytecode_length(Bytecode::Enter), pc_offset);
                EXPECT_EQ(JitTieringEnabled, current->has_jit_code());
                EXPECT_TRUE(has_native_layout<Function>(accumulator));
                EXPECT_EQ(Value::from_smi(42), fp[parameter_register(0)]);
                for(Value *slot = current->interpreter_frame_low(fp);
                    slot <= fp + FrameHeaderContinuationOffset; ++slot)
                    EXPECT_TRUE(slot->is_not_present());
            },
            &observation);
        vm->start_forcing_safepoints(SafepointAction::ExplicitFullCollection);
        Value result = fixture.call(L"target", Value::from_smi(42));
        vm->stop_forcing_safepoints();
        vm->set_safepoint_callback_for_testing(nullptr, nullptr);
        EXPECT_TRUE(observation.observed);
        EXPECT_EQ(Value::from_smi(42), result);
        EXPECT_EQ(JitTieringEnabled ? 0u : 1u,
                  observation.target->jit_tiering_budget);
        CodeObject *adapter =
            vm->clover_function_entry_adapter(thread, 1).value();
        EXPECT_EQ(0u, adapter->jit_tiering_budget);
        EXPECT_FALSE(adapter->has_jit_code());
    }

    TEST(AArch64Execution, DeclinesNativeFunctionsWithoutBytecode)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        TValue<Function> intrinsic =
            make_intrinsic_function(
                &context.vm(), +[](ThreadState *) { return Value::None(); })
                .value();
        TValue<Function> extension =
            make_extension_function(
                &context.vm(), interned_string(thread, L"identity"),
                +[](clover_context *, clover_handle arg) { return arg; },
                Optional<TValue<String>>::none())
                .value();
        for(TValue<Function> fn: {intrinsic, extension})
        {
            CodeObject *code = fn.extract()->code_object.extract();
            auto result = compile_jit_code(*thread, *code);
            ASSERT_FALSE(result);
            EXPECT_EQ(JitCodeError::NoBytecode,
                      std::get<JitCodeError>(result.error()));
        }
    }

    TEST(AArch64Execution, DeclinesUnencodableRecoveryFrame)
    {
        cl::test::VmTestContext context;
        CodeObject *code = context.compile_file(L"pass\n");
        code->n_temporaries = 32765;
        auto result = compile_jit_code(*context.thread(), *code);
        ASSERT_FALSE(result);
        EXPECT_EQ(RegisterAllocationError::UnsupportedRecoveryFrame,
                  std::get<RegisterAllocationError>(result.error()));
    }

    TEST(AArch64Execution, DeclinesUnencodableRebasedStackArgument)
    {
        cl::test::VmTestContext context;
        CodeObject *code = context.compile_file(L"pass\n");
        // The snapshot fits, but the last incoming argument is at slot 32770.
        code->function_signature.n_parameters = 16387;
        auto result = compile_jit_code(*context.thread(), *code);
        ASSERT_FALSE(result);
        EXPECT_EQ(RegisterAllocationError::UnsupportedRecoveryFrame,
                  std::get<RegisterAllocationError>(result.error()));
    }

    TEST(AArch64Execution, DeclinesOversizedCombinedRecoveryState)
    {
        cl::test::VmTestContext context;
        CodeObject *code = context.compile_file(L"pass\n");
        // Ordinary state fits alongside two fixed operands. The continuation
        // pair consumes the remaining capacity before any fixed operands.
        code->function_signature.n_parameters = 16381;
        code->n_temporaries = 16381;
        ASSERT_EQ(Instruction::OperandCountMask,
                  BytecodeStateOrder(*code).snapshot_size());
        auto result = compile_jit_code(*context.thread(), *code);
        ASSERT_FALSE(result);
        EXPECT_EQ(RegisterAllocationError::UnsupportedRecoveryFrame,
                  std::get<RegisterAllocationError>(result.error()));
    }

    TEST(AArch64Execution, AttributeStoresRememberBothOwnersAfterEachMinor)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class A: pass
a = A()
a.first = None
for i in range(32):
    setattr(a, "pad" + str(i), i)
a.last = None
def receiver(): return a
def collect(): pass
def write(obj, x, y):
    obj.first = x
    obj.last = y
def first(): return a.first
def last(): return a.last
write(a, None, None)
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        auto &vm = *thread->get_machine();
        vm.set_allocation_budget_for_testing(0);
        ASSERT_TRUE(fixture.jit_compile(L"write"));
        StackRoot<> receiver(thread, fixture.call(L"receiver"));
        vm.request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::None(), fixture.call(L"collect"));
        auto *object = receiver.raw_value().get_ptr<Object>();
        auto *storage = object->overflow_storage.get();
        ASSERT_NE(nullptr, storage);
        for(double n: {1.5, 3.5})
        {
            ASSERT_EQ(HeapGenerationState::Old, object->generation_state());
            ASSERT_EQ(HeapGenerationState::Old, storage->generation_state());
            for(double v: {0.5, n})
            {
                Value x = box_float(thread, v);
                Value y = box_float(thread, -v);
                ASSERT_EQ(Value::None(),
                          fixture.call(L"write", receiver.raw_value(), x, y));
                EXPECT_EQ(HeapGenerationState::OldRemembered,
                          object->generation_state());
                EXPECT_EQ(HeapGenerationState::OldRemembered,
                          storage->generation_state());
            }
            // The only remaining references to the floats are in the two slots.
            vm.request_collection(CollectionKind::Minor);
            ASSERT_EQ(Value::None(), fixture.call(L"collect"));
            ASSERT_FALSE(vm.safepoint_requests().pending());
            ASSERT_EQ(object, receiver.raw_value().get_ptr<Object>());
            ASSERT_EQ(storage, object->overflow_storage.get());
            EXPECT_EQ(n, fixture.call(L"first").get_ptr<Float>()->value());
            EXPECT_EQ(-n, fixture.call(L"last").get_ptr<Float>()->value());
        }
    }

    TEST(AArch64Execution, AttributeStoreResumesBeforeShapeAndDescriptorChanges)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class A: pass
class B: pass
a = A()
a.x = 0
b = B()
b.other = 17
b.x = 0
def write(obj, v): obj.x = v
def setter(obj, v): obj.saved = v + 1
def check_shape():
    write(b, 41)
    return b.other + b.x
def check_descriptor():
    A.x = property(lambda self: self.saved, setter)
    write(a, 72)
    return a.saved
write(a, 1)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"write"));
        EXPECT_EQ(Value::from_smi(58), fixture.call(L"check_shape"));
        EXPECT_EQ(Value::from_smi(73), fixture.call(L"check_descriptor"));
    }

    TEST(AArch64Execution, AttributeStorePreservesAccumulator)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class A: pass
a = A()
a.x = 0
def receiver(): return a
def read(): return a.x
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        StackRoot<> receiver(thread, fixture.call(L"receiver"));
        // Python assignment statements do not expose the accumulator.
        auto *vm = thread->get_machine();
        auto *scope = thread->make_internal_raw<Scope>(thread, nullptr);
        CodeObjectBuilder builder(vm, nullptr, vm->global_builtins_module(),
                                  scope, interned_string(thread, L"store"));
        builder.configure_positional_function(2);
        uint32_t name =
            builder.allocate_constant(interned_string(thread, L"x").raw_value())
                .value();
        builder.emit_ldar(0, parameter_register(1)).value();
        builder.emit_store_attr(0, parameter_register(0), name).value();
        builder.emit_return(0).value();
        StackHeapRoot<CodeObject> code(thread, builder.finalize().value());
        StackRoot<TValue<Function>> store(
            thread, thread->make_object_value<Function>(
                        TValue<CodeObject>::from_oop(code.get()),
                        Optional<TValue<String>>::none()));
        ASSERT_EQ(Value::True(),
                  thread->call_clovervm_function(
                      store.value(), receiver.raw_value(), Value::True()));
        auto compilation = compile_jit_code(*thread, *code.get());
        ASSERT_TRUE(compilation);
        code->publish_jit_code(std::move(compilation).value());
        EXPECT_EQ(Value::from_smi(42), thread->call_clovervm_function(
                                           store.value(), receiver.raw_value(),
                                           Value::from_smi(42)));
        EXPECT_EQ(Value::from_smi(42), fixture.call(L"read"));
    }

    TEST(AArch64Execution, LoadMethodRecoversBoundAndUnboundCalls)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def plus_one(x): return x + 1
def plus_two(x): return x + 2
class A:
    def method(self, x): return self.base + x
    static = staticmethod(plus_one)
a = A()
b = A()
a.base = 10
b.base = 20
a.own = plus_one
b.own = plus_two
def bound(obj): return obj.method(3)
def static_call(obj): return obj.static(3)
def own(obj): return obj.own(3)
def constant(obj): return obj.__class__()
bound(a)
static_call(a)
own(a)
constant(a)
def check():
    assert bound(b) == 23
    assert static_call(b) == 4
    assert own(b) == 5
    assert constant(b).__class__ is A
    a.own = plus_two
    assert own(a) == 5
    a.method = plus_one
    assert bound(a) == 4
    A.static = staticmethod(plus_two)
    assert static_call(b) == 5
    A.method = lambda self, x: x + 40
    return bound(b)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name:
            {L"bound", L"static_call", L"own", L"constant"})
        {
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
            EXPECT_EQ(1u, observer.indirect_calls);
        }
        EXPECT_EQ(Value::from_smi(43), fixture.call(L"check"));
    }

    TEST(AArch64Execution, LoadMethodKeepsBindingAcrossArgumentEvaluation)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class A:
    def method(self, x): return x + 1
a = A()
def replace(obj):
    obj.method = lambda x: x + 2
    return 40
def invoke(obj): return obj.method(replace(obj))
def check():
    assert invoke(a) == 41
    return invoke(a)
invoke(A())
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"invoke", JitCompilerOptions{&observer}));
        EXPECT_EQ(2u, observer.indirect_calls);
        EXPECT_EQ(Value::from_smi(42), fixture.call(L"check"));
    }

    TEST(AArch64Execution, MethodCallMismatchDoesNotRepeatArgumentEvaluation)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
calls = []
def argument():
    calls.append(1)
    return 40
def original(x): return x + 1
def replacement(x): return x + 2
class A: pass
a = A()
a.method = original
def invoke(obj): return obj.method(argument())
def check():
    a.method = replacement
    result = invoke(a)
    assert len(calls) == 2
    return result
invoke(a)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"original"));
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"invoke", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);
        ASSERT_EQ(1u, observer.direct_calls);
        EXPECT_EQ(Value::from_smi(42), fixture.call(L"check"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, SpecialMethodLengthInvalidatesCompiledTarget)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
length = len
def size(self, result=7): return result
class A:
    __len__ = size
a = A()
def measure(): return length(a)
def replace():
    A.__len__ = lambda self: 13
measure()
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"size"));
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"length", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.direct_calls);
        EXPECT_EQ(Value::from_smi(7), fixture.call(L"measure"));
        ASSERT_EQ(Value::None(), fixture.call(L"replace"));
        EXPECT_EQ(Value::from_smi(13), fixture.call(L"measure"));
    }

    TEST(AArch64Execution, ListItemHandlersCarryEffectsAndPropagateExceptions)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def get(xs, i): return xs[i]
def put(xs, i, v): xs[i] = v
def remove(xs, i): del xs[i]
def read_slice(xs, s): return xs[s]
def read_step(xs, s): return xs[s]
def write_slice(xs, s, v): xs[s] = v
def write_step(xs, s, v): xs[s] = v

def check():
    xs = [0, 1, 2, 3]
    put(xs, -1, 4)
    assert get(xs, 3) == 4
    remove(xs, -2)
    assert xs == [0, 1, 4]
    assert read_slice(xs, slice(1, None)) == [1, 4]
    assert read_step(xs, slice(None, None, -1)) == [4, 1, 0]
    write_slice(xs, slice(1, 2), [2, 3])
    assert xs == [0, 2, 3, 4]
    write_step(xs, slice(None, None, -1), xs)
    assert xs == [4, 3, 2, 0]
    return True

def errors():
    xs = [1, 2]
    try: get(xs, 2)
    except IndexError: pass
    else: return False
    try: put(xs, -3, 0)
    except IndexError: pass
    else: return False
    try: remove(xs, 2)
    except IndexError: pass
    else: return False
    try: read_slice(xs, slice("bad", None))
    except TypeError: pass
    else: return False
    try: read_step(xs, slice(None, None, 0))
    except ValueError: pass
    else: return False
    try: write_slice(xs, slice(0, 1), 7)
    except TypeError: pass
    else: return False
    try: write_step(xs, slice(None, None, 2), [3, 4])
    except ValueError: pass
    else: return False
    return xs == [1, 2]
check()
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        struct Observer : JitCompilationObserver
        {
            std::vector<TrustedHandlerEffects> calls;
            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                for(const Block *block: graph.blocks())
                    for(Instruction instruction: block->instructions())
                        if(instruction.kind() ==
                           InstructionKind::NoSafepointCall)
                            calls.push_back(
                                instruction.as<NoSafepointCallInstruction>()
                                    .target()
                                    .effects);
            }
        };
        auto compile = [&](const wchar_t *name, TrustedHandlerEffects effects) {
            SCOPED_TRACE(name);
            Observer observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
            ASSERT_EQ(1u, observer.calls.size());
            EXPECT_EQ(effects, observer.calls.front());
        };
        using E = TrustedHandlerEffects;
        compile(L"get", E::MayRaise);
        compile(L"put", E::MayRaise | E::MutateExistingObjects);
        compile(L"remove", E::MayRaise | E::MutateExistingObjects);
        for(const wchar_t *name: {L"read_slice", L"read_step"})
            compile(name, E::MayRaise | E::Allocate);
        for(const wchar_t *name: {L"write_slice", L"write_step"})
            compile(name, E::MayRaise | E::MutateExistingObjects | E::Allocate);

        EXPECT_EQ(Value::True(), fixture.call(L"check"));
        EXPECT_EQ(Value::True(), fixture.call(L"errors"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution,
         InlineTruthinessConvertsValuesAndResumesAfterMembership)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
calls = []
class Container:
    def __contains__(self, key):
        calls.append(key)
        return self.value
class Operand:
    def __bool__(self):
        calls.append("bool")
        return False
container = Container()
def member(c): return 7 in c
def missing(c): return 7 not in c
def negate(x): return not x
def either(x): return x or 42
def both(x): return x and 42
container.value = 0
member(container)
missing(container)
def membership(x, expected):
    container.value = x
    return member(container) is expected and missing(container) is (not expected)
def fallback():
    container.value = Operand()
    before = len(calls)
    return (member(container) is False and missing(container) is True
            and calls[before:] == [7, "bool", 7, "bool"])
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name:
            {L"member", L"missing", L"negate", L"either", L"both"})
        {
            SCOPED_TRACE(name);
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
        }

        auto check = [&](Value input, bool truthy) {
            Value expected = truthy ? Value::True() : Value::False();
            Value inverted = truthy ? Value::False() : Value::True();
            EXPECT_EQ(Value::True(),
                      fixture.call(L"membership", input, expected));
            EXPECT_EQ(inverted, fixture.call(L"negate", input));
            EXPECT_EQ(truthy ? input : Value::from_smi(42),
                      fixture.call(L"either", input));
            EXPECT_EQ(truthy ? Value::from_smi(42) : input,
                      fixture.call(L"both", input));
        };
        check(Value::None(), false);
        check(Value::False(), false);
        check(Value::True(), true);
        check(Value::from_smi(0), false);
        check(Value::from_smi(value_smi_min), true);
        check(Value::Ellipsis(), true);
        EXPECT_EQ(Value::True(), fixture.call(L"fallback"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, CachedBooleanValidatesOnceAndPropagatesExceptions)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
calls = []
error = ValueError("truth")
class A:
    def __bool__(self):
        calls.append(1)
        if self.value is error: raise error
        return self.value
class Container:
    def __contains__(self, item):
        calls.append(2)
        return item
def member(c, x): return x in c
def invert(x): return not x
def choose(x): return x or 42
a = A()
c = Container()
a.value = True
assert member(c, a) is True and invert(a) is False and choose(a) is a
def check():
    calls.clear()
    a.value = False
    assert member(c, a) is False and invert(a) is True and choose(a) == 42
    assert calls == [2, 1, 1, 1]
    calls.clear()
    a.value = 1
    try: member(c, a)
    except TypeError: pass
    else: return False
    try: invert(a)
    except TypeError: pass
    else: return False
    try: choose(a)
    except TypeError: pass
    else: return False
    assert calls == [2, 1, 1, 1]
    calls.clear()
    a.value = error
    try: choose(a)
    except ValueError as caught:
        return caught is error and calls == [1]
    return False
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name: {L"member", L"invert", L"choose"})
        {
            SCOPED_TRACE(name);
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
            EXPECT_EQ(std::wstring_view(name) == L"member" ? 2u : 1u,
                      observer.indirect_calls);
        }
        EXPECT_EQ(Value::True(), fixture.call(L"check"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution,
         CachedBooleanDirectCallAndDefaultTrueRespectInvalidation)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def truth(self): return self.value
class A:
    __bool__ = truth
class B: pass
a = A()
a.value = True
b = B()
def choose(x): return x and 42
def default_true(x): return not x
def zero(x): return not x
def check():
    assert choose(a) == 42 and default_true(b) is False
    assert zero(0.0) is True and zero(1.5) is False
    assert choose(0) == 0
    A.__bool__ = lambda self: False
    B.__bool__ = lambda self: False
    return choose(a) is a and default_true(b) is True
choose(a)
default_true(b)
zero(0.0)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"truth"));
        for(const wchar_t *name: {L"choose", L"default_true", L"zero"})
        {
            SCOPED_TRACE(name);
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
            EXPECT_EQ(std::wstring_view(name) == L"choose" ? 1u : 0u,
                      observer.direct_calls);
        }
        EXPECT_EQ(Value::True(), fixture.call(L"check"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, CachedLengthValidatesOnceAtTheContinuation)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
calls = []
class A:
    def __len__(self):
        calls.append(1)
        return self.value
class Container:
    def __contains__(self, item):
        calls.append(2)
        return item
def member(c, x): return x in c
def invert(x): return not x
def choose(x): return x or 42
a = A()
c = Container()
a.value = 2
assert member(c, a) is True and invert(a) is False and choose(a) is a
def check():
    for value in (0, False, True, 2, 1 << 62):
        calls.clear()
        a.value = value
        assert member(c, a) is bool(value)
        assert invert(a) is (not value)
        if value: assert choose(a) is a
        else: assert choose(a) == 42
        assert calls == [2, 1, 1, 1]
    return (reject(-1, ValueError) and reject(None, TypeError)
            and reject(1 << 64, OverflowError))
def reject(value, error):
    calls.clear()
    a.value = value
    try: member(c, a)
    except error: pass
    else: return False
    try: invert(a)
    except error: pass
    else: return False
    try: choose(a)
    except error: pass
    else: return False
    assert calls == [2, 1, 1, 1]
    return True
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name: {L"member", L"invert", L"choose"})
        {
            SCOPED_TRACE(name);
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
            EXPECT_EQ(std::wstring_view(name) == L"member" ? 2u : 1u,
                      observer.indirect_calls);
        }
        EXPECT_EQ(Value::True(), fixture.call(L"check"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    static Value test_list_length(ThreadState *, Value receiver)
    {
        return Value::from_smi(
            static_cast<int64_t>(receiver.get_ptr<List>()->size()));
    }

    TEST(AArch64Execution, CachedLengthCallsIntrinsicTrustedAndCompiledTargets)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def length(self): return self.value
class A:
    __len__ = length
a = A()
a.value = 0
def choose(x): return x and 42
def empty(x): return not x
def trusted_empty(x): return not x
assert choose(a) is a and empty([]) is True and trusted_empty([]) is True
def check():
    assert trusted_empty([]) is True and trusted_empty([1]) is False
    assert choose(a) is a and empty([]) is True
    a.value = 3
    return choose(a) == 42 and empty([1]) is False
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"length"));
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"choose", JitCompilerOptions{&observer}));
        EXPECT_EQ(1u, observer.direct_calls);
        ASSERT_TRUE(
            fixture.jit_compile(L"empty", JitCompilerOptions{&observer}));
        EXPECT_EQ(1u, observer.indirect_calls);

        // list.__len__ is an intrinsic. Keep its real lookup guards and
        // substitute a trusted implementation only at this second site.
        auto &cache = fixture.code_object(L"trusted_empty")
                          ->inline_caches.operator_caches[0];
        ASSERT_EQ(TruthResultKind::Length, cache.truth_result_kind);
        using Handler = TrustedHandlerDefinition<test_list_length,
                                                 TrustedHandlerEffects::None>;
        cache = OperatorInlineCache::trusted_handler_call(
            cache.operand_shape_keys[0], ShapeKey{}, Handler::resolution(),
            cache.operand_lookup_validity_cells[0], nullptr);
        cache.truth_result_kind = TruthResultKind::Length;
        ManagedCallObserver trusted;
        ASSERT_TRUE(fixture.jit_compile(L"trusted_empty",
                                        JitCompilerOptions{&trusted}));
        EXPECT_EQ(1u, trusted.native_calls);
        EXPECT_EQ(Value::True(), fixture.call(L"check"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, CachedLengthRecoversMovedReceiverForBigInt)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
import gc
class A:
    def __len__(self):
        self = None
        if collect: gc.collect()
        return 1 << 62
collect = False
receiver = A()
def choose(): return receiver or 42
def operand(): return receiver
assert choose() is receiver
collect = True
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"choose", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);
        StackRoot<> receiver(thread, fixture.call(L"operand"));
        expect_moved_operand_on_return(fixture, L"choose", receiver);
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(AArch64Execution, CachedBooleanJumpPreservesMovedReceiver)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
import gc
class A:
    def __bool__(self):
        self = None
        if collect: gc.collect()
        return True
collect = False
receiver = A()
def choose(): return receiver or 42
def operand(): return receiver
assert choose() is receiver
collect = True
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"choose", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);
        StackRoot<> receiver(thread, fixture.call(L"operand"));
        expect_moved_operand_on_return(fixture, L"choose", receiver);
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(AArch64Execution, ItemAndMembershipCallsPreserveArgumentOrder)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
queries = []
class A:
    def __setitem__(self, key, value):
        self.key = key
        self.value = value
    def __contains__(self, key):
        queries.append(key)
        return self.key == key
    def __getitem__(self, key):
        if self.key != key: raise KeyError(key)
        return self.value
    def __delitem__(self, key):
        assert self.key == key
        self.value = None
a = A()
def store(o, k, v): o[k] = v
def lookup(o, k): return o[k]
def increment(o, k): o[k] += 1
def contains(o, k): return k in o
def remove(o, k): del o[k]
def collect(): pass
def check():
    store(a, 19, 5)
    increment(a, 19)
    assert lookup(a, 19) == 6
    value = []
    store(a, 19, value)
    before = len(queries)
    assert contains(a, 19) and not contains(a, 20)
    assert queries[before:] == [19, 20]
    assert lookup(a, 19) is value
    remove(a, 19)
    assert lookup(a, 19) is None
    try: lookup(a, 20)
    except KeyError: return True
    return False
check()
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        for(const wchar_t *name: {L"store", L"lookup", L"remove"})
        {
            SCOPED_TRACE(name);
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
            ASSERT_EQ(1u, observer.indirect_calls);
        }
        ManagedCallObserver update;
        ASSERT_TRUE(
            fixture.jit_compile(L"increment", JitCompilerOptions{&update}));
        ASSERT_EQ(2u, update.indirect_calls);
        ManagedCallObserver membership;
        ASSERT_TRUE(
            fixture.jit_compile(L"contains", JitCompilerOptions{&membership}));
        ASSERT_EQ(1u, membership.indirect_calls);
        thread->get_machine()->request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::None(), fixture.call(L"collect"));
        EXPECT_EQ(Value::True(), fixture.call(L"check"));
        ASSERT_FALSE(thread->has_pending_exception());
    }

    TEST(AArch64Execution, BoundMethodPropagatesThroughDirectAndIndirectCalls)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
error = ValueError("method")
calls = []
def fail(self, x):
    calls.append(self)
    raise x
class A:
    method = fail
a = A()
def indirect_call(obj, x): return obj.method(x)
def direct_call(obj, x): return obj.method(x)
def check(invoke):
    before = len(calls)
    try:
        invoke(a, error)
    except ValueError as caught:
        return caught is error and len(calls) == before + 1 and calls[-1] is a
    return False
check(indirect_call)
check(direct_call)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ManagedCallObserver indirect;
        ASSERT_TRUE(fixture.jit_compile(L"indirect_call",
                                        JitCompilerOptions{&indirect}));
        ASSERT_EQ(1u, indirect.indirect_calls);
        EXPECT_EQ(Value::True(),
                  fixture.call(L"check",
                               fixture.function(L"indirect_call").raw_value()));
        ASSERT_FALSE(fixture.thread()->has_pending_exception());

        ASSERT_TRUE(fixture.jit_compile(L"fail"));
        ManagedCallObserver direct;
        ASSERT_TRUE(
            fixture.jit_compile(L"direct_call", JitCompilerOptions{&direct}));
        ASSERT_EQ(1u, direct.direct_calls);
        EXPECT_EQ(Value::True(),
                  fixture.call(L"check",
                               fixture.function(L"direct_call").raw_value()));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, AttributeReadReloadsSlotsAndExitsOnLookupChanges)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class A:
    shared = 17
class B:
    x = 81
a = A()
a.x = 42
for i in range(32):
    setattr(a, "pad" + str(i), i)
a.last = 37
def overflow(obj): return obj.last
def own(obj): return obj.x
def inherited(obj): return obj.shared
def constant(obj): return obj.__class__
def check():
    assert overflow(a) == 37
    a.last = 71
    assert overflow(a) == 71
    assert own(a) == 42
    a.x = 73
    assert own(a) == 73
    assert inherited(a) == 17
    assert constant(a) is A
    assert constant(B()) is B
    A.shared = 22
    assert inherited(a) == 22
    A.x = property(lambda self: 93)
    assert own(a) == 93
    return own(B())
overflow(a)
own(a)
inherited(a)
constant(a)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        const auto &cache = fixture.code_object(L"overflow")
                                ->inline_caches.attribute_read_caches.at(0);
        ASSERT_EQ(StorageKind::Overflow, cache.plan.storage_location.kind);
        for(const wchar_t *name:
            {L"own", L"inherited", L"constant", L"overflow"})
            ASSERT_TRUE(fixture.jit_compile(name));
        EXPECT_EQ(Value::from_smi(81), fixture.call(L"check"));
    }

    TEST(AArch64Execution, GlobalReadReloadsOverflowAfterCollectionAndRebinding)
    {
        PythonJitExecutionFixture fixture;
        std::wstring source;
        for(uint32_t i = 0; i < ModuleObject::module_inline_storage_slot_count;
            ++i)
            source += L"padding" + std::to_wstring(i) + L" = 0\n";
        source += LR"(
x = [42]
def read(): return x
def collect(): pass
def replace():
    global x
    x = 73
read()
)";
        fixture.execute_module(source.c_str());
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"read"));
        StackRoot<> original(thread, fixture.call(L"read"));
        ASSERT_TRUE(original.raw_value().is_collectible_ptr());
        const int64_t before = original.raw_value().as.integer;
        thread->get_machine()->request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::None(), fixture.call(L"collect"));
        ASSERT_NE(before, original.raw_value().as.integer);
        EXPECT_EQ(original.raw_value(), fixture.call(L"read"));
        ASSERT_EQ(Value::None(), fixture.call(L"replace"));
        const auto &cache = fixture.code_object(L"read")
                                ->inline_caches.module_global_read_caches[0];
        ASSERT_EQ(StorageKind::Overflow, cache.slot.storage_location.kind);
        ASSERT_TRUE(cache.matches());
        EXPECT_EQ(Value::from_smi(73), fixture.call(L"read"));
    }

    TEST(AArch64Execution, UnusedAdditionStillDispatchesAndRaises)
    {
        for(bool use_float: {false, true})
        {
            SCOPED_TRACE(use_float ? "float" : "SMI");
            PythonJitExecutionFixture fixture;
            fixture.execute_module(LR"(
calls = []
class A:
    def __add__(self, other):
        calls.append(other)
        return 0

def discard(a, b):
    a + b
    return 42

def probe(x):
    discard(A(), x)
    return len(calls)

def invalid(x):
    try:
        return discard(x, None)
    except TypeError:
        return 73
)");
            ASSERT_FALSE(fixture.thread()->has_pending_exception());
            StackRoot<> x(fixture.thread(),
                          use_float ? fixture.thread()
                                          ->make_object_value<Float>(1.5)
                                          .raw_value()
                                    : Value::from_smi(1));
            ASSERT_EQ(Value::from_smi(42),
                      fixture.call(L"discard", x.raw_value(), x.raw_value()));
            ASSERT_TRUE(fixture.jit_compile(L"discard"));
            EXPECT_EQ(Value::from_smi(1),
                      fixture.call(L"probe", x.raw_value()));
            EXPECT_EQ(Value::from_smi(73),
                      fixture.call(L"invalid", x.raw_value()));
            EXPECT_FALSE(fixture.thread()->has_pending_exception());
        }
    }

    TEST(AArch64Execution, GlobalReadRaisesAfterDeletionEvenWhenUnused)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
x = 1
def discard():
    unused = x
    return 42
def remove():
    global x
    del x
def probe():
    try:
        return discard()
    except NameError:
        return 73
discard()
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"discard"));
        EXPECT_EQ(Value::from_smi(42), fixture.call(L"probe"));
        ASSERT_EQ(Value::None(), fixture.call(L"remove"));
        EXPECT_EQ(Value::from_smi(73), fixture.call(L"probe"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, GlobalReadResolvesShadowedBuiltin)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def read(): return len
def shadow():
    global len
    len = 42
read()
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        StackRoot<> builtin(fixture.thread(), fixture.call(L"read"));
        ASSERT_TRUE(fixture.jit_compile(L"read"));
        EXPECT_EQ(builtin.raw_value(), fixture.call(L"read"));
        ASSERT_EQ(Value::None(), fixture.call(L"shadow"));
        EXPECT_EQ(Value::from_smi(42), fixture.call(L"read"));
    }

    TEST(AArch64Execution, ScopeBuiltinsFindCallerAfterWrapperSideExit)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        for(const wchar_t *name: {L"globals", L"locals"})
        {
            Value builtin =
                context.vm()
                    .global_builtins_module()
                    .extract()
                    ->get_own_property(interned_string(thread, name));
            CodeObject *wrapper =
                builtin.get_ptr<Function>()->code_object.extract();
            auto compilation = compile_jit_code(*thread, *wrapper);
            ASSERT_TRUE(compilation);
            wrapper->publish_jit_code(compilation.value());
        }

        EXPECT_EQ(Value::True(), context.run_file(LR"(
marker = 81
assert globals()["marker"] == 81
assert locals()["marker"] == 81
def probe():
    assert globals()["marker"] == 81
    try:
        locals()
    except NotImplementedError:
        return True
    return False
probe()
)"));
    }

    TEST(AArch64Execution, GlobalReadFeedsBothRecursiveFibonacciCalls)
    {
        ManagedCallObserver observer;
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def fib(n):
    if n <= 1:
        return n
    return fib(n - 1) + fib(n - 2)
fib(4)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"fib", JitCompilerOptions{&observer}));
        EXPECT_EQ(2u, observer.indirect_calls);
        EXPECT_EQ(Value::from_smi(144),
                  fixture.call(L"fib", Value::from_smi(12)));
    }

    TEST(AArch64Execution, TiersWideFunctionWithBoundStackArgument)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def wide(a, b, c, d, e, f, g, h, i=9): return i
def caller(): return wide(1, 2, 3, 4, 5, 6, 7, 8)
)");
        CodeObject *target = fixture.code_object(L"wide");
        target->jit_tiering_budget = 1;
        EXPECT_EQ(Value::from_smi(9), fixture.call(L"caller"));
        EXPECT_EQ(JitTieringEnabled, target->has_jit_code());
        EXPECT_EQ(Value::from_smi(9), fixture.call(L"caller"));
    }

    TEST(AArch64Execution, CallsPublishedLambdaWithDefaultsAndClosure)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def make(x):
    return lambda y=1: x + y

first = make(7)
second = make(20)

def run():
    return first() + second(4)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_EQ(fixture.code_object(L"first"),
                  fixture.code_object(L"second"));
        ASSERT_TRUE(fixture.jit_compile(L"first"));
        EXPECT_EQ(Value::from_smi(32), fixture.call(L"run"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, PublishedLambdaObservesNonlocalWriteAfterSideExit)
    {
        struct Observation
        {
            CodeObject *code;
            StackRoot<Value> reader;
            bool observed = false;
        };
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def make(value):
    def write(replacement):
        nonlocal value
        value = replacement
    return lambda: value, write

original = []
other = []
replacement = []
first = make(original)
second = make(other)
first_read = first[0]
first_write = first[1]
second_read = second[0]
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        CodeObject *code = fixture.code_object(L"first_read");
        ASSERT_EQ(code, fixture.code_object(L"second_read"));
        ASSERT_FALSE(fixture.is_jit_compiled(L"first_read"));
        auto global = [code, thread = fixture.thread()](const wchar_t *name) {
            return code->get_defining_module().extract()->get_own_property(
                interned_string(thread, name));
        };
        Observation observation{code, {fixture.thread(), Value::not_present()}};
        VirtualMachine *machine = fixture.thread()->get_machine();
        // The native entry adapter can poll before calling the reader.
        machine->start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        machine->set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *thread, Value accumulator, Value *,
               CodeObject *current, uint32_t pc_offset,
               const PublishedFrameState &record) {
                auto &state = *static_cast<Observation *>(opaque);
                if(current == state.code && !state.observed)
                {
                    EXPECT_EQ(1u, thread->managed_entry_depth());
                    state.observed = true;
                    EXPECT_EQ(static_cast<uint8_t>(Bytecode::CopyFreeVars),
                              current->code[pc_offset]);
                    EXPECT_EQ(state.reader.value(), accumulator);
                    EXPECT_EQ(state.reader.value(),
                              record.accumulator_or_not_present);
                }
            },
            &observation);

        auto check_read = [&](const wchar_t *name,
                              const wchar_t *expected_name) {
            SCOPED_TRACE(name);
            StackRoot<Value> expected(fixture.thread(), global(expected_name));
            observation.reader = global(name);
            observation.observed = false;
            Value result = fixture.call(name);
            EXPECT_EQ(0u, fixture.thread()->managed_entry_depth());
            EXPECT_EQ(expected.value(), result);
            EXPECT_TRUE(observation.observed);
            EXPECT_FALSE(fixture.thread()->has_pending_exception());
        };
        check_read(L"first_read", L"original");

        ASSERT_TRUE(fixture.jit_compile(L"first_read"));
        ASSERT_TRUE(fixture.is_jit_compiled(L"second_read"));
        // The interpreted entry poll and compiled side exit both resume at
        // CopyFreeVars.
        check_read(L"first_read", L"original");
        check_read(L"second_read", L"other");

        ASSERT_EQ(Value::None(),
                  fixture.call(L"first_write", global(L"replacement")));
        EXPECT_FALSE(fixture.is_jit_compiled(L"first_write"));
        check_read(L"first_read", L"replacement");
        check_read(L"second_read", L"other");
        machine->set_safepoint_callback_for_testing(nullptr, nullptr);
    }

    TEST(AArch64Execution,
         FunctoolsReduceCallsPublishedCallbackAcrossSafepoints)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
from functools import reduce
def subtract(a, b): return a - b
def run(): return reduce(subtract, [10, 2, 3])
)");
        ASSERT_TRUE(fixture.jit_compile(L"subtract"));
        ASSERT_TRUE(fixture.jit_compile(L"run"));
        fixture.thread()->get_machine()->start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_EQ(Value::from_smi(5), fixture.call(L"run"));
    }

    TEST(AArch64Execution, EntryPollNeedsFunctionOnlyForCopyFreeVars)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
value = 42
def plain():
    return value
def make(captured):
    return lambda: captured
reader = make(value)
)");
        // Both bodies exit immediately. Insert a poll before recovery to
        // inspect the live inputs of the translated entry itself.
        struct InsertPoll
        {
            RewriteInsertion at_block_entry(RewriteContext &context,
                                            const GraphQueries &queries,
                                            const Block &block)
            {
                if(&block != queries.graph().normal_entry_block())
                    return RewriteInsertion::none();
                return RewriteInsertion::insert(
                    {context.make_instruction<PollInstruction>()});
            }
        } insert_poll;

        for(const wchar_t *name: {L"plain", L"reader"})
        {
            const CodeObject *code = fixture.code_object(name);
            const bool closure = code == fixture.code_object(L"reader");
            ASSERT_EQ(closure ? 1u : 0u, code->n_freevars);
            CompilationSession session{*fixture.thread()};
            auto builder = GraphBuilder::core(session);
            CoreBytecodeTranslator translator(*fixture.thread()->get_machine(),
                                              *code, builder);
            ControlFlowGraph *graph = translator.translate();
            ASSERT_EQ(FrameAboveFpSlots + (closure ? 1u : 0u),
                      graph->normal_entry_block()->parameters().size());
            GraphRewriter rewriter(session, *graph);
            rewriter.rewrite_instructions(InstructionTraversal(), insert_poll);
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
            ASSERT_TRUE(allocation);
            const auto &machine = *allocation.value().graph;
            ASSERT_EQ(1u, machine.reference_map_count());
            const auto roots = machine.reference_map(ReferenceMapId(0));
            ASSERT_EQ(closure ? 1u : 0u, roots.size());
            if(closure)
                EXPECT_EQ(ResolvedLocation::reg({RegisterClass::GPR, 20}),
                          roots.front());
        }
    }

    TEST(AArch64Execution, RecoversLiveAccumulatorAtEarlySideExit)
    {
        struct Observation
        {
            CodeObject *code = nullptr;
            Value expected = Value::not_present();
            bool observed = false;
        };
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def value(): return 7\n"
                               L"def run(): return value()\n"
                               L"def run_after_store():\n"
                               L"    local = 3\n"
                               L"    local += 6\n"
                               L"    return value()\n");
        Observation observation;
        fixture.thread()->get_machine()->set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *, Value accumulator, Value *fp,
               CodeObject *code, uint32_t pc_offset,
               const PublishedFrameState &record) {
                auto &state = *static_cast<Observation *>(opaque);
                if(code != state.code ||
                   code->code[pc_offset] !=
                       static_cast<uint8_t>(Bytecode::LdaGlobalTo))
                {
                    return;
                }
                state.observed = true;
                EXPECT_EQ(state.expected, accumulator);
                EXPECT_EQ(state.expected, record.accumulator_or_not_present);
                EXPECT_EQ(fp - code->get_interpreter_below_fp_slots(),
                          record.frame_low());
                for(Value *slot = record.frame_low();
                    slot < fp - FrameBelowFpSlots - code->n_locals -
                               code->n_temporaries;
                    ++slot)
                {
                    EXPECT_EQ(Value::not_present(), *slot);
                }
            },
            &observation);

        for(const wchar_t *name: {L"run", L"run_after_store"})
        {
            CodeObject *code = fixture.code_object(name);
            auto result = compile_jit_code(*fixture.thread(), *code);
            ASSERT_TRUE(result);
            StackHeapRoot<JitCodeObject> compiled(fixture.thread(),
                                                  result.value());
            publish_with_safepoint_on_compiled_entry(*fixture.thread(), *code,
                                                     *compiled.get());
            observation = {code, name == std::wstring_view(L"run")
                                     ? Value::not_present()
                                     : Value::from_smi(9)};
            fixture.thread()->get_machine()->clear_safepoint_request();
            EXPECT_EQ(Value::from_smi(7), fixture.call(name));
            EXPECT_TRUE(observation.observed);
        }
        fixture.thread()->get_machine()->set_safepoint_callback_for_testing(
            nullptr, nullptr);
    }

    TEST(AArch64Execution, CopyFreeVarsSideExitRecoversEachFunction)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        auto name =
            context.vm().get_or_create_interned_string_value(L"capture");
        Scope *scope = thread->make_internal_raw<Scope>(thread, nullptr);
        CodeObjectBuilder builder(&context.vm(), nullptr,
                                  context.vm().global_builtins_module(), scope,
                                  name);
        builder.configure_positional_function(0);
        uint32_t slot = scope->register_slot_index_for_write(thread, name);
        builder.set_n_freevars(1);
        uint32_t copy_pc = builder.emit_copy_free_vars(0).value();
        builder.emit_load_cell_checked(0, local_register(slot)).value();
        builder.emit_return(0).value();
        CodeObject *code = builder.finalize().value();
        auto compilation = compile_jit_code(*thread, *code);
        ASSERT_TRUE(compilation);
        code->publish_jit_code(std::move(compilation).value());

        struct Observation
        {
            CodeObject *code;
            uint32_t copy_pc;
            Borrowed<TValue<Function>> expected;
            bool observed = false;
        };
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        auto observe = [](void *opaque, ThreadState *, Value accumulator,
                          Value *, CodeObject *current, uint32_t pc_offset,
                          const PublishedFrameState &record) {
            auto &state = *static_cast<Observation *>(opaque);
            if(current == state.code && pc_offset == state.copy_pc)
            {
                state.observed = true;
                EXPECT_EQ(state.expected.raw_value(), accumulator);
                EXPECT_EQ(state.expected.raw_value(),
                          record.accumulator_or_not_present);
            }
        };

        auto make_function = [&](int64_t captured) {
            auto cell =
                thread->make_object_value<Cell>(Value::from_smi(captured));
            StackRoot<TValue<Tuple>> closure(
                context.thread(), thread->make_object_value<Tuple>(1));
            closure.extract()->initialize_item_unchecked(thread, 0,
                                                         cell.raw_value());
            return thread->make_object_value<Function>(
                TValue<CodeObject>::from_oop(code),
                Optional<TValue<String>>::none(),
                Optional<TValue<Tuple>>::none(),
                Optional<TValue<Tuple>>::some(closure.value()));
        };
        std::array<StackRoot<TValue<Function>>, 2> functions{
            {{thread, make_function(13)}, {thread, make_function(73)}}};
        for(size_t index = 0; index < functions.size(); ++index)
        {
            Observation observation{code, copy_pc, functions[index].borrow()};
            context.vm().set_safepoint_callback_for_testing(observe,
                                                            &observation);
            EXPECT_EQ(Value::from_smi(index == 0 ? 13 : 73),
                      thread->call_clovervm_function(functions[index].value()));
            context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
            EXPECT_TRUE(observation.observed);
        }
    }

    TEST(AArch64Execution, SideExitPollPreservesCallerRootsAndOperatorRetry)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def finish(value, fail):
    if fail:
        raise ValueError("after side exit")
    return value

def target(self, fail):
    local = 1
    local += 2
    return finish(local, fail)

class Left:
    __add__ = target

left = Left()

def run(fail):
    held = [17]
    try:
        result = left + fail
    except ValueError:
        return held[0]
    return result + held[0]
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ThreadState *thread = fixture.thread();
        CodeObject *target = fixture.code_object(L"target");
        auto result = compile_jit_code(*thread, *target);
        ASSERT_TRUE(result);
        StackHeapRoot<JitCodeObject> compiled(fixture.thread(), result.value());
        publish_with_safepoint_on_compiled_entry(*thread, *target,
                                                 *compiled.get());

        struct Observation
        {
            CodeObject *target;
            CodeObject *caller;
            size_t polls = 0;
        } observation{target, fixture.code_object(L"run")};
        VirtualMachine *vm = thread->get_machine();
        // Compiled entry requests the only poll expected for each call.
        vm->stop_forcing_safepoints();
        vm->set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *current_thread, Value accumulator,
               Value *fp, CodeObject *code, uint32_t pc_offset,
               const PublishedFrameState &record) {
                auto &observation = *static_cast<Observation *>(opaque);
                if(code != observation.target)
                {
                    return;
                }
                ++observation.polls;
                EXPECT_EQ(Bytecode::LdaGlobalTo,
                          Bytecode(code->code[pc_offset]));
                EXPECT_EQ(Value::from_smi(3), accumulator);
                EXPECT_EQ(fp - code->get_interpreter_below_fp_slots(),
                          record.frame_low());
                for(Value *slot = record.frame_low();
                    slot < fp - FrameBelowFpSlots - code->n_locals -
                               code->n_temporaries;
                    ++slot)
                {
                    EXPECT_EQ(Value::not_present(), *slot);
                }
                Value *bridge = decode_frame_payload_ptr<Value *>(
                    fp[FrameHeaderPreviousFpOffset]);
                ASSERT_EQ(&cl_resume_jit_from_side_exit,
                          decode_frame_payload_ptr<const char *>(
                              fp[FrameHeaderCompiledReturnPcOffset]));
                Value *adapter = decode_frame_payload_ptr<Value *>(
                    bridge[FrameHeaderPreviousFpOffset]);
                ASSERT_EQ(&cl_resume_interpreter_from_jit,
                          decode_frame_payload_ptr<const char *>(
                              bridge[FrameHeaderCompiledReturnPcOffset]));
                Value *caller_fp = decode_frame_payload_ptr<Value *>(
                    adapter[FrameHeaderPreviousFpOffset]);
                auto *caller = caller_fp[FrameHeaderCodeObjectOffset]
                                   .get_ptr<CodeObject>();
                ASSERT_EQ(observation.caller, caller);
                const uint8_t *return_pc =
                    decode_frame_payload_ptr<const uint8_t *>(
                        caller_fp[FrameHeaderSavedPcOffset]);
                EXPECT_EQ(Bytecode::CheckOperatorNotImplemented,
                          Bytecode(*return_pc));
                Value *caller_low =
                    caller_fp - caller->get_interpreter_below_fp_slots();
                EXPECT_EQ(code->interpreter_frame_pointer(caller_low), adapter);
                EXPECT_EQ(adapter - FrameAboveFpSlots, bridge);
                EXPECT_EQ(code->interpreter_frame_pointer(bridge), fp);
                EXPECT_TRUE(caller_fp[FrameHeaderContinuationOffset].is_smi());
                EXPECT_EQ(caller_fp[parameter_register(0)],
                          caller_fp[FrameHeaderSavedOperandOffset]);
                RegisterIndex held_reg =
                    caller->get_local_scope_ptr()->lookup_slot_index_local(
                        interned_string(current_thread, L"held"));
                ASSERT_GE(held_reg, 0);
                Value held =
                    caller_fp[caller->register_for_scope_slot(held_reg)];
                ASSERT_TRUE(held.is_collectible_ptr());
                auto roots = cl::test::collect_thread_roots(*current_thread);
                EXPECT_TRUE(roots.contains(held.as.ptr));

                bool saw_caller = false;
                bool saw_held = false;
                visit_native_stack_root_slots(
                    *current_thread, NativeStackWalk::from_native_safepoint(),
                    [&](HeapReferenceSlot slot) {
                        HeapObject *object = slot.load_pointer();
                        saw_caller |= object == caller;
                        saw_held |= object == held.as.ptr;
                    });
                EXPECT_TRUE(saw_caller);
                EXPECT_TRUE(saw_held);
            },
            &observation);
        vm->clear_safepoint_request();
        EXPECT_EQ(Value::from_smi(20), fixture.call(L"run", Value::False()));
        EXPECT_EQ(1u, observation.polls);
        vm->clear_safepoint_request();
        EXPECT_EQ(Value::from_smi(17), fixture.call(L"run", Value::True()));
        EXPECT_EQ(2u, observation.polls);
        EXPECT_FALSE(thread->has_pending_exception());
        vm->set_safepoint_callback_for_testing(nullptr, nullptr);
    }

    TEST(AArch64Execution, ClosureFreeOperatorRecoversEmptyAccumulator)
    {
        struct Observation
        {
            CodeObject *code;
            bool observed = false;
        };
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
result = True
def contains_impl(self, needle):
    return result
class Container:
    __contains__ = contains_impl
container = Container()
def probe():
    return 7 in container
)");
        ASSERT_TRUE(fixture.jit_compile(L"contains_impl"));
        Observation observation{fixture.code_object(L"contains_impl")};
        fixture.thread()->get_machine()->start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        fixture.thread()->get_machine()->set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *, Value accumulator, Value *,
               CodeObject *code, uint32_t pc_offset,
               const PublishedFrameState &record) {
                auto &state = *static_cast<Observation *>(opaque);
                if(code != state.code ||
                   pc_offset != bytecode_length(Bytecode::Enter))
                {
                    return;
                }
                state.observed = true;
                EXPECT_EQ(Value::not_present(), accumulator);
                EXPECT_EQ(Value::not_present(),
                          record.accumulator_or_not_present);
            },
            &observation);

        for(int attempt = 0; attempt < 2; ++attempt)
        {
            observation.observed = false;
            EXPECT_EQ(Value::True(), fixture.call(L"probe"));
            EXPECT_TRUE(observation.observed);
        }
        fixture.thread()->get_machine()->stop_forcing_safepoints();
        fixture.thread()->get_machine()->set_safepoint_callback_for_testing(
            nullptr, nullptr);
    }

    TEST(AArch64Execution, RootsJitReturnValueAtInterpreterReentrySafepoint)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def identity(value):\n"
                               L"    return value\n"
                               L"def caller(value):\n"
                               L"    return identity(value)\n");
        ThreadState *thread = fixture.thread();
        CodeObject *identity = fixture.code_object(L"identity");
        auto compilation = compile_jit_code(*thread, *identity);
        ASSERT_TRUE(compilation);
        StackHeapRoot<JitCodeObject> compiled(fixture.thread(),
                                              compilation.value());
        publish_with_safepoint_on_compiled_entry(*thread, *identity,
                                                 *compiled.get());

        TValue<String> target =
            thread->make_object_value<String>(L"JIT return value");
        void *target_address = target.raw_value().as.ptr;
        VirtualMachine *vm = thread->get_machine();
        auto &pool = vm->get_slab_pool();
        ASSERT_TRUE(pool.contains_active_address_for_testing(target_address));
        JitReturnSafepointObservation observation{
            fixture.code_object(L"caller"), target.raw_value()};
        vm->set_safepoint_callback_for_testing(observe_jit_return_safepoint,
                                               &observation);
        vm->clear_safepoint_request();
        thread->set_trace_interpreter_instructions(true);
        testing::internal::CaptureStderr();
        Value result = fixture.call(L"caller", target.raw_value());
        std::string trace = testing::internal::GetCapturedStderr();
        thread->set_trace_interpreter_instructions(false);
        vm->set_safepoint_callback_for_testing(nullptr, nullptr);

        EXPECT_EQ(target.raw_value(), result);
        EXPECT_TRUE(observation.observed);
        EXPECT_TRUE(pool.contains_active_address_for_testing(target_address));
        EXPECT_NE(std::string::npos, trace.find(">>> enter caller\n"));
        EXPECT_EQ(std::string::npos, trace.find(">>> enter identity\n"));
    }

    namespace
    {
        enum class MembershipTraceMode
        {
            Disabled,
            Enabled
        };

        enum class MembershipCalleeMode
        {
            Compiled,
            Interpreted
        };

        void check_membership_jit_entry(MembershipTraceMode trace_mode,
                                        MembershipCalleeMode callee_mode)
        {
            struct Observation
            {
                CodeObject *caller;
                Value target = Value::not_present();
                bool observed = false;
            };
            PythonJitExecutionFixture fixture;
            fixture.execute_module(LR"(
def contains_impl(self, needle):
    return needle == 7
class Container:
    __contains__ = contains_impl
container = Container()
def probe(needle):
    return needle in container
contains_impl(container, 7)
)");
            ASSERT_FALSE(fixture.thread()->has_pending_exception());
            if(callee_mode == MembershipCalleeMode::Compiled)
            {
                ASSERT_TRUE(fixture.jit_compile(L"contains_impl"));
            }
            ASSERT_EQ(callee_mode == MembershipCalleeMode::Compiled,
                      fixture.is_jit_compiled(L"contains_impl"));
            // The fixture module owns the function and its code throughout.
            Observation observation{fixture.code_object(L"probe")};
            ASSERT_FALSE(fixture.is_jit_compiled(L"probe"));
            fixture.thread()->get_machine()->start_forcing_safepoints(
                cl::SafepointAction::ExplicitFullCollection);
            fixture.thread()->get_machine()->set_safepoint_callback_for_testing(
                [](void *opaque, ThreadState *, Value accumulator, Value *,
                   CodeObject *code, uint32_t pc_offset,
                   const PublishedFrameState &record) {
                    auto *state = static_cast<Observation *>(opaque);
                    // Returns restore the caller before polling. Observe the
                    // exact Contains continuation, not a later safepoint which
                    // happens to hold the same Boolean value.
                    uint32_t contains_length =
                        bytecode_length(Bytecode::Contains);
                    if(code != state->caller || pc_offset < contains_length ||
                       code->code[pc_offset - contains_length] !=
                           static_cast<uint8_t>(Bytecode::Contains))
                    {
                        return;
                    }
                    if(accumulator == state->target)
                    {
                        state->observed = true;
                        EXPECT_EQ(state->target,
                                  record.accumulator_or_not_present);
                    }
                },
                &observation);
            fixture.thread()->set_trace_interpreter_instructions(
                trace_mode == MembershipTraceMode::Enabled);
            if(trace_mode == MembershipTraceMode::Enabled)
            {
                testing::internal::CaptureStderr();
            }

            // The first call resolves a cold membership cache; the second
            // reuses it. Entry polls re-arm the request before Contains.
            for(int needle: {7, 8})
            {
                observation.target =
                    needle == 7 ? Value::True() : Value::False();
                observation.observed = false;
                EXPECT_EQ(observation.target,
                          fixture.call(L"probe", Value::from_smi(needle)));
                EXPECT_FALSE(fixture.thread()->has_pending_exception());
                EXPECT_TRUE(observation.observed);
            }
            if(trace_mode == MembershipTraceMode::Enabled)
            {
                std::string trace = testing::internal::GetCapturedStderr();
                size_t first_contains = trace.find("Contains");
                EXPECT_NE(std::string::npos, trace.find(">>> enter probe\n"));
                EXPECT_NE(std::string::npos, first_contains);
                EXPECT_NE(first_contains, trace.rfind("Contains"));
                EXPECT_NE(std::string::npos,
                          trace.find("Return", trace.rfind("Contains")));
            }
            fixture.thread()->set_trace_interpreter_instructions(false);
            fixture.thread()->get_machine()->set_safepoint_callback_for_testing(
                nullptr, nullptr);
            fixture.thread()->get_machine()->stop_forcing_safepoints();
            EXPECT_FALSE(fixture.is_jit_compiled(L"probe"));
        }
    }  // namespace

    TEST(AArch64Execution, MembershipJitEntryPreservesPendingSafepoints)
    {
        check_membership_jit_entry(MembershipTraceMode::Disabled,
                                   MembershipCalleeMode::Compiled);
    }

    TEST(AArch64Execution, MembershipJitEntryPreservesTracingDispatch)
    {
        check_membership_jit_entry(MembershipTraceMode::Enabled,
                                   MembershipCalleeMode::Compiled);
    }

    TEST(AArch64Execution, MembershipTracingPreservesInterpreterReturnSafepoint)
    {
        check_membership_jit_entry(MembershipTraceMode::Enabled,
                                   MembershipCalleeMode::Interpreted);
    }

    TEST(AArch64Execution, WideAddResumesAtPrefixWithLiveTemporary)
    {
        PythonJitExecutionFixture fixture;
        // Reuse one value across the locals to force a distant temporary
        // without also forcing a large number of distinct spills.
        std::wstring source = L"def add(x, y):\n";
        for(int i = 0; i < 128; ++i)
            source += L"    pad" + std::to_wstring(i) + L" = x\n";
        source += LR"(
    if x is None:
        return 7
    return (y + 1) + x
def invoke(x):
    return add(x, 1)
)";
        source += L"for i in range(" +
                  std::to_wstring(InitialJitTieringBudget) +
                  L"):\n    assert add(40, 1) == 42\n";
        fixture.execute_module(source.c_str());
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_EQ(JitTieringEnabled, fixture.is_jit_compiled(L"add"));
        if constexpr(!JitTieringEnabled)
            ASSERT_TRUE(fixture.jit_compile(L"add"));
        EXPECT_EQ(Value::from_smi(7), fixture.call(L"invoke", Value::None()));

        ThreadState *thread = fixture.thread();
        thread->get_machine()->clear_safepoint_request();
        thread->set_trace_interpreter_instructions(true);
        testing::internal::CaptureStderr();
        Value fast = fixture.call(L"invoke", Value::from_smi(40));
        std::string fast_trace = testing::internal::GetCapturedStderr();
        testing::internal::CaptureStderr();
        // A bool fails the SMI guard on the second addition.
        Value slow = fixture.call(L"invoke", Value::True());
        std::string slow_trace = testing::internal::GetCapturedStderr();
        thread->set_trace_interpreter_instructions(false);
        EXPECT_EQ(Value::from_smi(42), fast);
        EXPECT_EQ(Value::from_smi(3), slow);
        EXPECT_NE(std::string::npos, fast_trace.find(">>> enter invoke\n"))
            << fast_trace;
        EXPECT_EQ(std::string::npos, fast_trace.find(">>> enter add\n"))
            << fast_trace;
        EXPECT_NE(std::string::npos, slow_trace.find("Wide16 Add "))
            << slow_trace;
    }

    TEST(AArch64Execution, PublishedCodeHandlesEmptyUnaryCaches)
    {
        PythonJitExecutionFixture fixture;
        std::wstring source = LR"(
def negate(value): return -value
def positive(value): return +value
def invert(value): return ~value
def check_errors():
    for operation in (negate, positive, invert):
        try:
            operation(None)
        except TypeError:
            pass
        else:
            return False
    return True
)";
        source += L"for index in range(" +
                  std::to_wstring(InitialJitTieringBudget + 2) + LR"():
    assert negate(19) == -19
    assert positive(19) == 19
    assert invert(19) == -20
)";
        fixture.execute_module(source.c_str());
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name: {L"negate", L"positive", L"invert"})
        {
            ASSERT_EQ(JitTieringEnabled, fixture.is_jit_compiled(name));
            if constexpr(!JitTieringEnabled)
            {
                ASSERT_TRUE(fixture.jit_compile(name));
            }
        }
        EXPECT_EQ(Value::from_smi(-23),
                  fixture.call(L"negate", Value::from_smi(23)));
        EXPECT_EQ(Value::from_smi(23),
                  fixture.call(L"positive", Value::from_smi(23)));
        EXPECT_EQ(Value::from_smi(-24),
                  fixture.call(L"invert", Value::from_smi(23)));
        EXPECT_EQ(Value::True(), fixture.call(L"check_errors"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, SMIShiftsAndDivmodCanReuseEitherInput)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 2;
        BytecodeStateOrder order(*code_object);
        using Op = BinaryArithmeticSMIWithSideExitSubkind;
        struct Case
        {
            Op op;
            int64_t lhs, rhs, expected, exit_rhs;
        };
        constexpr Case cases[] = {
            {Op::RShiftSMIWithSideExit, -7, 1, -4, 64},
            {Op::LShiftSMIWithSideExit, -1, 58, value_smi_min, 59},
            {Op::FloorDivSMIWithSideExit, 7, -3, -3, 0},
            {Op::ModSMIWithSideExit, 7, -3, -2, 0},
            // The tagged divisor has zero in its low 32 bits.
            {Op::FloorDivSMIWithSideExit, 7, 1LL << 27, 0, 0},
            {Op::ModSMIWithSideExit, 7, 1LL << 27, 7, 0},
        };
        CodeCache cache;
        MachineAddress thunk = cl::detail::MachineAddressAccess::from_pointer(
            reinterpret_cast<const void *>(&cl_test_guard_exit));
        for(const Case &test: cases)
        {
            SCOPED_TRACE(static_cast<int>(test.op));
            for(PhysicalRegister dst: {x0, x1})
            {
                SCOPED_TRACE(dst == x0 ? "lhs" : "rhs");
                CompilationSession session{test::compiler_thread()};
                auto builder = GraphBuilder::machine(session, {});
                builder.set_bytecode_state_order(order);
                Block *entry = builder.emplace_block();
                ParameterInstruction lhs =
                    builder.emplace_parameter<ParameterInstruction>(entry);
                ParameterInstruction rhs =
                    builder.emplace_parameter<ParameterInstruction>(entry);
                // Only the other input remains live for side-exit recovery.
                std::array inputs = {ProgramValueRef(dst == x0 ? rhs : lhs)};
                SideExitRegionId region = make_single_value_exit(
                    builder, order, BytecodePCOffset{17});
                auto op = builder.emplace_instruction<
                    BinaryArithmeticSMIWithSideExitInstruction>(
                    entry, test.op, TaggedValueRef(lhs), TaggedValueRef(rhs),
                    inputs, region);
                MovInstruction move =
                    builder.emplace_instruction<MovInstruction>(
                        entry, TaggedValueRef(op));
                builder.emplace_instruction<BareReturnInstruction>(
                    entry, TaggedValueRef(move));
                ControlFlowGraph *graph = builder.finalize();
                HandAssignedLocations locations;
                locations.assign_result(lhs.id(), PhysicalLocation::reg(x0));
                locations.assign_result(rhs.id(), PhysicalLocation::reg(x1));
                locations.assign_result(op.id(), PhysicalLocation::reg(dst));
                locations.assign_result(move.id(), PhysicalLocation::reg(x0));
                auto emission = emit_aarch64_from_cfg(
                    *graph, std::move(locations).finish(*graph), cache,
                    side_exit_targets(thunk));
                ASSERT_TRUE(emission);
                PublishedCode code = std::move(emission).value();
                auto run = [&](int64_t right) {
                    return execute_published_jit(
                        code, {static_cast<uint64_t>(
                                   Value::from_smi(test.lhs).as.integer),
                               static_cast<uint64_t>(
                                   Value::from_smi(right).as.integer)});
                };
                EXPECT_EQ(static_cast<uint64_t>(
                              Value::from_smi(test.expected).as.integer),
                          run(test.rhs));
                EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                          run(test.exit_rhs));
            }
        }
    }

    TEST(AArch64Execution, SMIShiftsAndDivmodRoundAndRecoverAtBoundaries)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def left(x, y): return x << y
def right(x, y): return x >> y
def divide(x, y): return x // y
def modulo(x, y): return x % y
def promoted(x):
    return left(1, 58) == divide(x, -1) == -x
def catches(operation, count, error):
    try:
        operation(7, count)
    except error:
        return True
    return False
def errors():
    return (catches(left, -1, ValueError) and catches(right, -1, ValueError)
            and catches(divide, 0, ZeroDivisionError)
            and catches(modulo, 0, ZeroDivisionError))
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name: {L"left", L"right", L"divide", L"modulo"})
        {
            SCOPED_TRACE(name);
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
        }
        auto check = [&](const wchar_t *name, int64_t x, int64_t y,
                         int64_t expected) {
            SCOPED_TRACE(name);
            SCOPED_TRACE(x);
            SCOPED_TRACE(y);
            EXPECT_EQ(
                Value::from_smi(expected),
                fixture.call(name, Value::from_smi(x), Value::from_smi(y)));
        };
        check(L"right", -7, 1, -4);
        check(L"right", value_smi_min, 63, -1);
        check(L"right", value_smi_max, 64, 0);
        check(L"right", -7, 64, -1);
        check(L"left", value_smi_min, 0, value_smi_min);
        check(L"left", -1, 58, value_smi_min);
        check(L"left", 0, 63, 0);
        check(L"left", 0, 64, 0);
        for(int64_t a: {-1, 1})
            for(int64_t b: {-1, 1})
            {
                check(L"divide", a * 7, b * 3, a == b ? 2 : -3);
                check(L"modulo", a * 7, b * 3, a == b ? b : 2 * b);
                check(L"divide", a * 6, b * 3, a * b * 2);
                check(L"modulo", a * 6, b * 3, 0);
            }
        check(L"divide", value_smi_min, 1, value_smi_min);
        check(L"modulo", value_smi_min, -1, 0);
        check(L"divide", value_smi_max, value_smi_min, -1);
        check(L"modulo", value_smi_max, value_smi_min, -1);
        EXPECT_EQ(Value::True(),
                  fixture.call(L"promoted", Value::from_smi(value_smi_min)));
        EXPECT_EQ(Value::True(), fixture.call(L"errors"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, UnarySMIExitsPreserveTheOriginalOperand)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def negate(x): return -x
def positive(x): return +x
def invert(x): return ~x
def promoted(x): return negate(x) == 1 << 58

calls = []
class Operand:
    def __neg__(self):
        calls.append("neg")
        return self
    def __pos__(self):
        calls.append("pos")
        return self
    def __invert__(self):
        calls.append("invert")
        return self
def fallback():
    x = Operand()
    return (negate(x) is x and positive(x) is x and invert(x) is x
            and calls == ["neg", "pos", "invert"])
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name: {L"negate", L"positive", L"invert"})
        {
            SCOPED_TRACE(name);
            // Reject an unconditional interpreter exit at the unary opcode.
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
        }

        const Value minimum = Value::from_smi(value_smi_min);
        const Value maximum = Value::from_smi(value_smi_max);
        EXPECT_EQ(minimum, fixture.call(L"positive", minimum));
        EXPECT_EQ(maximum, fixture.call(L"invert", minimum));
        EXPECT_EQ(minimum, fixture.call(L"invert", maximum));
        EXPECT_EQ(Value::from_smi(-value_smi_max),
                  fixture.call(L"negate", maximum));
        EXPECT_EQ(Value::True(), fixture.call(L"promoted", minimum));
        EXPECT_EQ(Value::True(), fixture.call(L"fallback"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, PublishedCodeResumesUntakenTernaryPower)
    {
        PythonJitExecutionFixture fixture;
        std::wstring source = LR"(
power = pow
class UnsupportedPower:
    def __pow__(self, exponent, modulus): return NotImplemented
def run(): return power(2, 3, 5)
def check_errors():
    try:
        power(2, 3, 0)
    except ValueError:
        pass
    else:
        return False
    try:
        power(UnsupportedPower(), 3, 5)
    except TypeError:
        return True
    return False
)";
        source += L"for index in range(" +
                  std::to_wstring(InitialJitTieringBudget + 2) + LR"():
    assert power(2, 3) == 8
)";
        fixture.execute_module(source.c_str());
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_EQ(JitTieringEnabled, fixture.is_jit_compiled(L"power"));
        if constexpr(!JitTieringEnabled)
        {
            ASSERT_TRUE(fixture.jit_compile(L"power"));
        }
        // The modular branch was not executed before compilation.
        EXPECT_EQ(Value::from_smi(3), fixture.call(L"run"));
        EXPECT_EQ(Value::from_smi(3), fixture.call(L"run"));
        EXPECT_EQ(Value::True(), fixture.call(L"check_errors"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
        EXPECT_EQ(Value::from_smi(3), fixture.call(L"run"));
    }

    TEST(AArch64Execution, InterpreterCallsPublishedTierAfterArgumentAdaptation)
    {
        PythonJitExecutionFixture fixture;
        std::wstring source = L"def collect(*args, **kwargs):\n"
                              L"    return args\n"
                              L"def invoke(): return collect(42, value=0)\n"
                              L"for index in range(" +
                              std::to_wstring(InitialJitTieringBudget - 2) +
                              L"):\n"
                              L"    collect(value=index)\n";
        fixture.execute_module(source.c_str());
        // Build the keyword plan before publishing the target.
        ASSERT_TRUE(has_native_layout<Tuple>(fixture.call(L"invoke")));
        const auto &caches =
            fixture.code_object(L"invoke")->inline_caches.keyword_call_caches;
        ASSERT_EQ(1u, caches.size());
        const auto &cache = caches.front();
        ASSERT_EQ(keyword_adaptation_entry(FunctionCallAdaptation::Full),
                  cache.adaptation_entry);
        const int32_t *destinations = cache.keyword_destinations.get();
        ASSERT_NE(nullptr, destinations);
        ASSERT_FALSE(fixture.is_jit_compiled(L"collect"));
        if constexpr(!JitTieringEnabled)
        {
            ASSERT_TRUE(fixture.jit_compile(L"collect"));
        }

        ThreadState *thread = fixture.thread();
        std::string trace;
        auto invoke = [&]() {
            thread->get_machine()->clear_safepoint_request();
            thread->set_trace_interpreter_instructions(true);
            testing::internal::CaptureStderr();
            Value result = fixture.call(L"invoke");
            trace = testing::internal::GetCapturedStderr();
            thread->set_trace_interpreter_instructions(false);
            EXPECT_NE(std::string::npos, trace.find(">>> enter invoke\n"))
                << trace;
            ASSERT_TRUE(has_native_layout<Tuple>(result));
            Tuple *arguments = native_cast<Tuple>(result);
            ASSERT_EQ(1u, arguments->size());
            EXPECT_EQ(Value::from_smi(42), arguments->item_unchecked(0));
            EXPECT_TRUE(fixture.is_jit_compiled(L"collect"));
            EXPECT_EQ(destinations, cache.keyword_destinations.get());
            EXPECT_EQ(keyword_adaptation_entry(FunctionCallAdaptation::Full),
                      cache.adaptation_entry);
        };

        if constexpr(JitTieringEnabled)
        {
            // The threshold call publishes while executing Enter.
            invoke();
            EXPECT_NE(std::string::npos, trace.find(">>> enter collect\n"))
                << trace;
        }
        // Both explicit and automatic publication affect the next call.
        invoke();
        EXPECT_EQ(std::string::npos, trace.find(">>> enter collect\n"))
            << trace;
    }

    TEST(AArch64Execution, CompilesBytecodeThroughJitCompiler)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_bytecode(const CodeObject &) override
            {
                saw_bytecode = true;
            }

            void on_core_ir_translated(const ControlFlowGraph &graph) override
            {
                translated_instruction_count =
                    graph.blocks().front()->instructions().size();
            }

            void on_core_ir_optimized(const ControlFlowGraph &graph) override
            {
                optimized_instruction_count =
                    graph.blocks().front()->instructions().size();
            }

            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                EXPECT_EQ(IRLevel::MachineSSA, graph.ir_level());
                saw_machine_ssa = true;
            }

            void on_machine_ir(const ControlFlowGraph &graph,
                               const EffectiveAssignments &) override
            {
                EXPECT_TRUE(saw_machine_ssa);
                EXPECT_EQ(IRLevel::Machine, graph.ir_level());
                saw_machine = true;
            }

            void on_machine_code(const PublishedCode &) override
            {
                EXPECT_TRUE(saw_machine);
                saw_machine_code = true;
            }

            bool saw_bytecode = false;
            bool saw_machine_ssa = false;
            bool saw_machine = false;
            bool saw_machine_code = false;
            size_t translated_instruction_count = 0;
            size_t optimized_instruction_count = 0;
        };

        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def identity(value):\n"
                               L"    unused = None\n"
                               L"    return value\n");
        Observer observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"identity", JitCompilerOptions{&observer}));
        EXPECT_TRUE(observer.saw_bytecode);
        EXPECT_TRUE(observer.saw_machine_ssa);
        EXPECT_TRUE(observer.saw_machine_code);
        EXPECT_GT(observer.translated_instruction_count,
                  observer.optimized_instruction_count);

        Value input = Value::from_smi(42);
        EXPECT_EQ(input, fixture.call(L"identity", input));
    }

    static void check_compiled_loop(PythonJitExecutionFixture &fixture,
                                    const wchar_t *entry, int iterations,
                                    Borrowed<TValue<Float>> value)
    {
        ThreadState *thread = fixture.thread();
        VirtualMachine &vm = *thread->get_machine();
        const JitCodeObject *jit = fixture.code_object(L"loop")->get_jit_code();
        ASSERT_EQ(1u, jit->reference_maps().entries().size());
        const MachineAddress continuation =
            jit->reference_maps().entries().front().pc;
        struct Observation
        {
            ThreadState *thread;
            MachineAddress continuation;
            Borrowed<TValue<Float>> value;
            int64_t previous;
            int polls = 0;
        } state{thread, continuation, value, value.raw_value().as.integer};

        // Entry and return can also collect. Count only this compiled poll.
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &) {
                auto &state = *static_cast<Observation *>(opaque);
                const NativeStackWalk *walk = state.thread->published_walk();
                ASSERT_NE(nullptr, walk);
                const int64_t current = state.value.raw_value().as.integer;
                const VirtualMachine *vm = state.thread->get_machine();
                walk->visit_frames(
                    [&](Value *, const char *pc, const Value *, const Value *) {
                        if(cl::detail::MachineAddressAccess::from_pointer(pc) ==
                           state.continuation)
                        {
                            EXPECT_EQ(StaticFrameKind::NativeOrJit,
                                      classify_frame(pc));
                            EXPECT_EQ(FrameKind::Jit, classify_frame(vm, pc));
                            EXPECT_NE(state.previous, current);
                            ++state.polls;
                        }
                    });
                state.previous = current;
            },
            &state);
        vm.start_forcing_safepoints(SafepointAction::ExplicitFullCollection);
        Value result =
            fixture.call(entry, Value::from_smi(iterations), value.raw_value());
        vm.stop_forcing_safepoints();
        vm.clear_safepoint_request();
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_EQ(iterations, state.polls);
        EXPECT_EQ(value.raw_value(), result);
        EXPECT_EQ(nullptr, thread->published_walk());
    }

    TEST(AArch64Execution, CompiledLoopRelocatesOnTakenAndFallthroughPolls)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def loop(n, value):
    while n:
        n -= 1
    return value

loop(2, None)
)");
        ASSERT_TRUE(fixture.jit_compile(L"loop"));
        StackRoot<TValue<Float>> value(
            fixture.thread(), fixture.thread()->make_object_value<Float>(42.0));
        check_compiled_loop(fixture, L"loop", 0, value.borrow());
        check_compiled_loop(fixture, L"loop", 1, value.borrow());
        check_compiled_loop(fixture, L"loop", 2, value.borrow());
    }

    TEST(AArch64Execution, WideCompiledLoopRecoversRelocatedAliasesAtSideExit)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def consume(value):
    return value

def loop(n, a, b, c, d, e, f, g, value):
    alias = value
    while n:
        n -= 1
    return consume(alias)

def invoke(n, value):
    return loop(n, 1, 2, 3, 4, 5, 6, 7, value)

invoke(2, None)
)");
        // Keep the loop feedback but force recovery at the global read.
        fixture.code_object(L"loop")
            ->inline_caches.module_global_read_caches[0]
            .clear();
        ASSERT_TRUE(fixture.jit_compile(L"loop"));
        // The last argument is the only incoming stack value. Its padding
        // neighbour must never be part of the roots.
        const auto maps = fixture.code_object(L"loop")
                              ->get_jit_code()
                              ->reference_maps()
                              .entries();
        ASSERT_EQ(1u, maps.size());
        const ReferenceMapView map = decode_reference_map(maps.front().map);
        ASSERT_EQ(FrameAboveFpSlots, map.highest_slot);
        ASSERT_FALSE(map.stack_bitmap.empty());
        EXPECT_NE(0u, map.stack_bitmap.front() & 1u);
        StackRoot<TValue<Float>> value(
            fixture.thread(), fixture.thread()->make_object_value<Float>(42.0));
        struct Recovery
        {
            CodeObject *loop;
            Borrowed<TValue<Float>> value;
            int exits = 0;
        } state{fixture.code_object(L"loop"), value.borrow()};
        VirtualMachine &vm = *fixture.thread()->get_machine();
        // The global load exits to the interpreter. Inspect its reconstructed
        // frame before the next forced collection can move the value again.
        vm.set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *, Value, Value *fp, CodeObject *code,
               uint32_t offset, const PublishedFrameState &) {
                auto &state = *static_cast<Recovery *>(opaque);
                if(code != state.loop ||
                   Bytecode(code->code[offset]) != Bytecode::LdaGlobalTo)
                    return;
                ++state.exits;
                EXPECT_EQ(Value::from_smi(0), fp[parameter_register(0)]);
                EXPECT_EQ(state.value.raw_value(), fp[parameter_register(8)]);
                EXPECT_EQ(state.value.raw_value(), fp[local_register(0)]);
            },
            &state);
        check_compiled_loop(fixture, L"invoke", 2, value.borrow());
        vm.set_safepoint_callback_for_testing(nullptr, nullptr);
        EXPECT_EQ(1, state.exits);
    }

    TEST(AArch64Execution, TranslatedIdentityRemainsFramelessAndPollFree)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def identity(x): return x\n");
        ASSERT_TRUE(fixture.jit_compile(L"identity"));
        const JitCodeObject *jit =
            fixture.code_object(L"identity")->get_jit_code();
        EXPECT_TRUE(jit->reference_maps().entries().empty());
        ASSERT_EQ(4u, jit->encoded_code_size());
        const void *entry = reinterpret_cast<const void *>(jit->entry().bits());
        EXPECT_EQ(0xd65f03c0u, instruction_at(entry, 0));  // ret
    }

    TEST(AArch64Execution, CompilesDuplicateEdgeArgumentsInBisectLoop)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def f(x, lo, hi):
    while lo < hi:
        mid = lo + hi
        if x < mid:
            hi = mid
        else:
            lo = mid + 1
    return lo

def invoke(x, lo):
    return f(x, lo, 2)

invoke(100, 0)
)");
        // On the hi = mid edge, mid is both the new bound and a live
        // temporary. The old materializer aborted before code publication.
        ASSERT_TRUE(fixture.jit_compile(L"f"));
        ASSERT_TRUE(fixture.is_jit_compiled(L"f"));
        EXPECT_EQ(
            Value::from_smi(3),
            fixture.call(L"invoke", Value::from_smi(100), Value::from_smi(0)));
        // A negative lower bound makes hi = mid shrink the interval.
        EXPECT_EQ(
            Value::from_smi(1),
            fixture.call(L"invoke", Value::from_smi(0), Value::from_smi(-1)));
    }

    TEST(AArch64Execution, CompilesPythonConstantFunction)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def answer():\n"
                               L"    return 42\n");
        ASSERT_TRUE(fixture.jit_compile(L"answer"));
        EXPECT_EQ(Value::from_smi(42), fixture.call(L"answer"));
    }

    TEST(AArch64Execution, CompilesPythonFunctionReturningSecondArgument)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def second(first, second):\n"
                               L"    return second\n");
        ASSERT_TRUE(fixture.jit_compile(L"second"));

        Value first = Value::from_smi(19);
        Value second = Value::from_smi(23);
        EXPECT_EQ(second, fixture.call(L"second", first, second));
    }

    TEST(AArch64Execution, CompilesPythonIs)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def is_same(lhs, rhs):\n"
                               L"    return lhs is rhs\n");
        ASSERT_TRUE(fixture.jit_compile(L"is_same"));

        EXPECT_EQ(Value::True(),
                  fixture.call(L"is_same", Value::None(), Value::None()));
        EXPECT_EQ(Value::False(),
                  fixture.call(L"is_same", Value::None(), Value::True()));
    }

    TEST(AArch64Execution, CompilesPythonIsNot)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def is_distinct(lhs, rhs):\n"
                               L"    return lhs is not rhs\n");
        ASSERT_TRUE(fixture.jit_compile(L"is_distinct"));

        EXPECT_EQ(Value::False(),
                  fixture.call(L"is_distinct", Value::None(), Value::None()));
        EXPECT_EQ(Value::True(),
                  fixture.call(L"is_distinct", Value::None(), Value::True()));
    }

    TEST(AArch64Execution, BoolConstructionUsesManagedTruthAndInvalidation)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class Truth:
    def __bool__(self): return True
value = Truth()
new_bool = bool.__new__
def convert(): return bool(value)
def direct(): return bool.__new__(bool, value)
def empty(): return bool()
def replace_truth():
    def truth(self): return False
    Truth.__bool__ = truth
def replace_with_length():
    del Truth.__bool__
    def length(self): return 1
    Truth.__len__ = length
def check_errors():
    try:
        bool.__new__(int, value)
    except TypeError:
        pass
    else:
        return False
    def bad_length(self): return -1
    Truth.__len__ = bad_length
    try:
        bool(value)
    except ValueError:
        return True
    return False
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(int i = 0; i < 4; ++i)
        {
            ASSERT_EQ(Value::True(), fixture.call(L"convert"));
            ASSERT_EQ(Value::True(), fixture.call(L"direct"));
        }
        ASSERT_TRUE(fixture.jit_compile(L"new_bool"));
        ASSERT_TRUE(fixture.jit_compile(L"convert"));
        ASSERT_TRUE(fixture.jit_compile(L"direct"));
        ASSERT_TRUE(fixture.jit_compile(L"empty"));
        EXPECT_TRUE(fixture.is_jit_compiled(L"new_bool"));
        EXPECT_EQ(Value::False(), fixture.call(L"empty"));
        EXPECT_EQ(Value::True(), fixture.call(L"convert"));
        EXPECT_EQ(Value::True(), fixture.call(L"direct"));
        ASSERT_EQ(Value::None(), fixture.call(L"replace_truth"));
        EXPECT_EQ(Value::False(), fixture.call(L"convert"));
        EXPECT_EQ(Value::False(), fixture.call(L"direct"));
        ASSERT_EQ(Value::None(), fixture.call(L"replace_with_length"));
        EXPECT_EQ(Value::True(), fixture.call(L"convert"));
        EXPECT_EQ(Value::True(), fixture.call(L"direct"));
        EXPECT_EQ(Value::True(), fixture.call(L"check_errors"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, InheritedObjectNeUsesManagedEqualityAndTruth)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"py(
class Truth:
    def __bool__(self): return False
class Equal:
    def __eq__(self, other): return Truth()
x = Equal()
y = Equal()
def shadow(other): raise AssertionError("instance shadow called")
x.__eq__ = shadow
def compare(): return x != y
def direct(): return object.__ne__(x, y)
def replace_truth():
    def truth(self): return True
    Truth.__bool__ = truth
def replace_equal():
    def equal(self, other): return NotImplemented
    Equal.__eq__ = equal
)py");
        // Warm the operator and generated helper caches before compiling
        // callers.
        for(int i = 0; i < 20; ++i)
        {
            EXPECT_EQ(Value::True(), fixture.call(L"compare"));
            EXPECT_EQ(Value::True(), fixture.call(L"direct"));
        }
        ASSERT_TRUE(fixture.jit_compile(L"compare"));
        ASSERT_TRUE(fixture.jit_compile(L"direct"));
        EXPECT_EQ(Value::True(), fixture.call(L"compare"));
        EXPECT_EQ(Value::True(), fixture.call(L"direct"));
        ASSERT_EQ(Value::None(), fixture.call(L"replace_truth"));
        EXPECT_EQ(Value::False(), fixture.call(L"compare"));
        EXPECT_EQ(Value::False(), fixture.call(L"direct"));
        ASSERT_EQ(Value::None(), fixture.call(L"replace_equal"));
        EXPECT_EQ(Value::True(), fixture.call(L"compare"));
        EXPECT_EQ(Value::NotImplemented(), fixture.call(L"direct"));
    }

    TEST(AArch64Execution, TrustedOrderingReentersPythonAndUnwindsOnce)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
import gc
calls = []
error = ValueError("comparison")
class Replace:
    def __eq__(self, other):
        calls.append(1)
        left[0] = 1
        gc.collect()
        return False
class Fail:
    def __eq__(self, other): return False
    def __lt__(self, other):
        calls.append(2)
        gc.collect()
        raise error

def lists(a, b): return a < b
def tuples(a, b): return a < b
def local(a, b):
    try: return a < b
    except ValueError as caught: return caught is error

lists([1], [2])
tuples((1,), (2,))
local([1], [2])
left = [Replace()]
def run():
    if not lists(left, [2]): return False
    try: tuples((Fail(),), (2,))
    except ValueError as caught:
        if caught is not error: return False
    else: return False
    return local([Fail()], [2]) and calls == [1, 2, 2]
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"lists"));
        ASSERT_TRUE(fixture.jit_compile(L"tuples"));
        ASSERT_TRUE(fixture.jit_compile(L"local"));

        auto maps = [&](const wchar_t *name) {
            return fixture.code_object(name)
                ->get_jit_code()
                ->reference_maps()
                .entries();
        };
        // The first PC is the entry poll. Observe the suspended operator
        // itself so an interpreter fallback cannot satisfy the test.
        ASSERT_EQ(2u, maps(L"lists").size());
        ASSERT_EQ(2u, maps(L"tuples").size());
        EXPECT_TRUE(maps(L"local").empty());
        struct Observation
        {
            ThreadState *thread;
            MachineAddress list_pc;
            MachineAddress tuple_pc;
            bool saw_list = false;
            bool saw_tuple = false;
        } state{thread, maps(L"lists").back().pc, maps(L"tuples").back().pc};
        VirtualMachine &vm = *thread->get_machine();
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &) {
                auto &seen = *static_cast<Observation *>(opaque);
                const NativeStackWalk *walk = seen.thread->published_walk();
                ASSERT_NE(nullptr, walk);
                walk->visit_frames(
                    [&](Value *, const char *pc, const Value *, const Value *) {
                        MachineAddress address =
                            cl::detail::MachineAddressAccess::from_pointer(pc);
                        seen.saw_list |= address == seen.list_pc;
                        seen.saw_tuple |= address == seen.tuple_pc;
                    });
            },
            &state);
        Value result = fixture.call(L"run");
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_TRUE(state.saw_list);
        EXPECT_TRUE(state.saw_tuple);
        EXPECT_EQ(Value::True(), result);
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(AArch64Execution, ManagedOperatorContinuesOnceAfterNotImplemented)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
calls = []
error = ValueError("comparison")
class A:
    def __iadd__(self, other):
        calls.append(1)
        if accept: return 99
        return NotImplemented
    def __add__(self, other):
        calls.append(2)
        return NotImplemented
    def __lt__(self, other):
        calls.append(4)
        raise error
    def __floordiv__(self, other):
        calls.append(other)
        return NotImplemented
class B:
    def __radd__(self, other):
        calls.append(3)
        return 42
a = A()
b = B()
def inplace(x, y):
    x += y
    return x
def compare(x, y): return x < y
def divide(x): return x // 5
accept = False
def fast():
    global accept
    accept = True
    calls.clear()
    return inplace(a, b) == 99 and calls == [1]
def run():
    calls.clear()
    if inplace(a, b) != 42: return False
    try: compare(a, b)
    except ValueError as caught:
        if caught is not error: return False
    else: return False
    try: divide(a)
    except TypeError: pass
    else: return False
    return calls == [1, 2, 3, 4, 5]
assert run()
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        for(const wchar_t *name: {L"inplace", L"compare", L"divide"})
        {
            SCOPED_TRACE(name);
            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(name, JitCompilerOptions{&observer}));
            EXPECT_EQ(1u, observer.indirect_calls);
        }
        EXPECT_EQ(Value::True(), fixture.call(L"run"));
        EXPECT_EQ(Value::True(), fixture.call(L"fast"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, ReflectedMethodRepairsSavedOperandAcrossCollection)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
import gc
calls = []
class A:
    def __add__(self, other):
        calls.append(2)
        return other
class B(A):
    def __radd__(self, other):
        calls.append(1)
        self = None
        if collect: gc.collect()
        return NotImplemented
collect = False
left = A()
right = B()
def add(): return left + right
def operand(): return right
def once(): return calls == [1, 2]
assert add() is right
calls.clear()
collect = True
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        const auto &ic =
            fixture.code_object(L"add")->inline_caches.operator_caches[0];
        ASSERT_TRUE(ic.reflected_untrusted_call);
        ManagedCallObserver observer;
        ASSERT_TRUE(fixture.jit_compile(L"add", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);
        // The caller needs right after the call solely to reconstruct
        // the saved accumulator on the retry path.
        StackRoot<> right(thread, fixture.call(L"operand"));
        expect_moved_operand_on_return(fixture, L"add", right);
        EXPECT_EQ(Value::True(), fixture.call(L"once"));
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(AArch64Execution, ModularPowerRetryPreservesTheModulus)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
power = pow
class Base:
    def __pow__(self, exponent, modulus): return NotImplemented
class Exponent:
    def __rpow__(self, base, modulus): return modulus
base = Base()
exponent = Exponent()
def run(m): return power(base, exponent, m)
assert run(17) == 17
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        struct Observer : JitCompilationObserver
        {
            bool saw_check = false;
            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                for(const Block *block: graph.blocks())
                    for(Instruction instruction: block->instructions())
                        saw_check |=
                            instruction.kind() ==
                            InstructionKind::CheckNotImplementedWithSideExit;
            }
        } observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"power", JitCompilerOptions{&observer}));
        ASSERT_TRUE(observer.saw_check);
        EXPECT_EQ(Value::from_smi(23),
                  fixture.call(L"run", Value::from_smi(23)));
        EXPECT_EQ(Value::Ellipsis(), fixture.call(L"run", Value::Ellipsis()));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, CompilesAllPythonSMIComparisons)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(
            L"def equal(lhs, rhs): return lhs == rhs\n"
            L"def not_equal(lhs, rhs): return lhs != rhs\n"
            L"def less(lhs, rhs): return lhs < rhs\n"
            L"def less_equal(lhs, rhs): return lhs <= rhs\n"
            L"def greater(lhs, rhs): return lhs > rhs\n"
            L"def greater_equal(lhs, rhs): return lhs >= rhs\n");
        for(const wchar_t *name: {L"equal", L"not_equal", L"less",
                                  L"less_equal", L"greater", L"greater_equal"})
        {
            ASSERT_TRUE(fixture.jit_compile(name)) << name;
        }

        Value small = Value::from_smi(-3);
        Value large = Value::from_smi(5);
        EXPECT_EQ(Value::False(), fixture.call(L"equal", small, large));
        EXPECT_EQ(Value::True(), fixture.call(L"equal", large, large));
        EXPECT_EQ(Value::True(), fixture.call(L"not_equal", small, large));
        EXPECT_EQ(Value::False(), fixture.call(L"not_equal", large, large));
        EXPECT_EQ(Value::True(), fixture.call(L"less", small, large));
        EXPECT_EQ(Value::False(), fixture.call(L"less", large, small));
        EXPECT_EQ(Value::True(), fixture.call(L"less_equal", small, large));
        EXPECT_EQ(Value::True(), fixture.call(L"less_equal", large, large));
        EXPECT_EQ(Value::True(), fixture.call(L"greater", large, small));
        EXPECT_EQ(Value::False(), fixture.call(L"greater", small, large));
        EXPECT_EQ(Value::True(), fixture.call(L"greater_equal", large, small));
        EXPECT_EQ(Value::True(), fixture.call(L"greater_equal", large, large));

        EXPECT_EQ(Value::True(),
                  fixture.call(L"equal", Value::True(), Value::from_smi(1)));
    }

    TEST(AArch64Execution, CompilesGuardedSMIAdditionWithoutGuardCopies)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                for(const Block *block: graph.blocks())
                {
                    for(Instruction instruction: block->instructions())
                    {
                        EXPECT_NE(InstructionKind::Mov, instruction.kind());
                        if(instruction.kind() ==
                           InstructionKind::InlineTagGuardWithSideExit)
                        {
                            ++inline_tag_guard_count;
                        }
                    }
                }
            }

            void on_machine_ir(const ControlFlowGraph &graph,
                               const EffectiveAssignments &) override
            {
                for(const Block *block: graph.blocks())
                {
                    for(Instruction instruction: block->instructions())
                    {
                        if(instruction.kind() == InstructionKind::RegisterMove)
                        {
                            ++move_count;
                        }
                    }
                }
            }

            size_t move_count = 0;
            size_t inline_tag_guard_count = 0;
        };

        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def add(lhs, rhs):\n"
                               L"    return lhs + rhs\n");
        Observer observer;
        ASSERT_TRUE(fixture.jit_compile(L"add", JitCompilerOptions{&observer}));
        EXPECT_EQ(2u, observer.inline_tag_guard_count);
        EXPECT_EQ(1u, observer.move_count);

        EXPECT_EQ(Value::from_smi(42), fixture.call(L"add", Value::from_smi(19),
                                                    Value::from_smi(23)));
    }

    TEST(AArch64Execution, SpecializesExactFloatTrustedHandlers)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                for(const Block *block: graph.blocks())
                {
                    for(Instruction instruction: block->instructions())
                    {
                        if(instruction.kind() ==
                           InstructionKind::NoSafepointCall)
                        {
                            ++no_safepoint_call_count;
                        }
                    }
                }
            }

            size_t no_safepoint_call_count = 0;
        };

        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def equal(lhs, rhs):\n"
                               L"    return lhs == rhs\n"
                               L"def add(lhs, rhs):\n"
                               L"    return lhs + rhs\n"
                               L"equal(1.0, 2.0)\n"
                               L"add(1.0, 2.0)\n");
        Observer comparison_observer;
        ASSERT_TRUE(fixture.jit_compile(
            L"equal", JitCompilerOptions{&comparison_observer}));
        EXPECT_EQ(0u, comparison_observer.no_safepoint_call_count);
        Observer arithmetic_observer;
        ASSERT_TRUE(fixture.jit_compile(
            L"add", JitCompilerOptions{&arithmetic_observer}));
        EXPECT_EQ(0u, arithmetic_observer.no_safepoint_call_count);

        StackRoot<TValue<Float>> one(
            fixture.thread(), fixture.thread()->make_object_value<Float>(1.0));
        StackRoot<TValue<Float>> two(
            fixture.thread(), fixture.thread()->make_object_value<Float>(2.0));
        EXPECT_EQ(Value::False(),
                  fixture.call(L"equal", one.value().raw_value(),
                               two.value().raw_value()));
        EXPECT_EQ(Value::True(), fixture.call(L"equal", one.value().raw_value(),
                                              one.value().raw_value()));
        StackRoot<Value> sum(fixture.thread(),
                             fixture.call(L"add", one.value().raw_value(),
                                          two.value().raw_value()));
        ASSERT_TRUE(has_native_layout<Float>(sum.raw_value()));
        EXPECT_DOUBLE_EQ(3.0, sum.raw_value().get_ptr<Float>()->value());
        EXPECT_EQ(Value::True(), fixture.call(L"equal", Value::from_smi(7),
                                              Value::from_smi(7)));
    }

    TEST(AArch64Execution, SpecializesExactFloatUnaryTrustedHandlers)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                for(const Block *block: graph.blocks())
                {
                    for(Instruction instruction: block->instructions())
                    {
                        if(instruction.kind() ==
                           InstructionKind::NoSafepointCall)
                        {
                            ++no_safepoint_call_count;
                        }
                        else if(instruction.kind() == InstructionKind::NegF64)
                        {
                            ++neg_f64_count;
                        }
                    }
                }
            }

            size_t no_safepoint_call_count = 0;
            size_t neg_f64_count = 0;
        };

        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def negate(value):\n"
                               L"    return -value\n"
                               L"def positive(value):\n"
                               L"    return +value\n"
                               L"negate(1.0)\n"
                               L"positive(1.0)\n");
        Observer negation_observer;
        ASSERT_TRUE(fixture.jit_compile(
            L"negate", JitCompilerOptions{&negation_observer}));
        EXPECT_EQ(0u, negation_observer.no_safepoint_call_count);
        EXPECT_EQ(1u, negation_observer.neg_f64_count);
        Observer positive_observer;
        ASSERT_TRUE(fixture.jit_compile(
            L"positive", JitCompilerOptions{&positive_observer}));
        EXPECT_EQ(0u, positive_observer.no_safepoint_call_count);
        EXPECT_EQ(0u, positive_observer.neg_f64_count);

        StackRoot<TValue<Float>> operand(
            fixture.thread(), fixture.thread()->make_object_value<Float>(2.5));
        StackRoot<Value> negated(
            fixture.thread(),
            fixture.call(L"negate", operand.value().raw_value()));
        ASSERT_TRUE(has_native_layout<Float>(negated.raw_value()));
        EXPECT_DOUBLE_EQ(-2.5, negated.raw_value().get_ptr<Float>()->value());
        fixture.thread()->get_machine()->request_collection(
            CollectionKind::Full);
        Value positive = fixture.call(L"positive", operand.raw_value());
        EXPECT_EQ(operand.raw_value(), positive);
    }

    TEST(AArch64Execution, PreservesFloatIdentityAcrossBranches)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def distinct(a, b, flag):\n"
                               L"    if flag is True:\n"
                               L"        x = a + b\n"
                               L"        y = a + b\n"
                               L"        sink = flag is True\n"
                               L"    else:\n"
                               L"        x = a - b\n"
                               L"        y = a - b\n"
                               L"        sink = flag is True\n"
                               L"    return x is y\n"
                               L"\n"
                               L"def aliased(a, b, flag):\n"
                               L"    if flag is True:\n"
                               L"        x = a + b\n"
                               L"        y = x\n"
                               L"        sink = flag is True\n"
                               L"    else:\n"
                               L"        x = a - b\n"
                               L"        y = x\n"
                               L"        sink = flag is True\n"
                               L"    return x is y\n");

        StackRoot<TValue<Float>> lhs(
            fixture.thread(), fixture.thread()->make_object_value<Float>(2.5));
        StackRoot<TValue<Float>> rhs(
            fixture.thread(), fixture.thread()->make_object_value<Float>(1.25));

        EXPECT_EQ(Value::False(), fixture.call(L"distinct", lhs.raw_value(),
                                               rhs.raw_value(), Value::True()));
        EXPECT_EQ(Value::False(),
                  fixture.call(L"distinct", lhs.raw_value(), rhs.raw_value(),
                               Value::False()));
        EXPECT_EQ(Value::True(), fixture.call(L"aliased", lhs.raw_value(),
                                              rhs.raw_value(), Value::True()));
        EXPECT_EQ(Value::True(), fixture.call(L"aliased", lhs.raw_value(),
                                              rhs.raw_value(), Value::False()));

        ASSERT_TRUE(fixture.jit_compile(L"distinct"));
        EXPECT_EQ(Value::False(), fixture.call(L"distinct", lhs.raw_value(),
                                               rhs.raw_value(), Value::True()));
        EXPECT_EQ(Value::False(),
                  fixture.call(L"distinct", lhs.raw_value(), rhs.raw_value(),
                               Value::False()));

        ASSERT_TRUE(fixture.jit_compile(L"aliased"));
        EXPECT_EQ(Value::True(), fixture.call(L"aliased", lhs.raw_value(),
                                              rhs.raw_value(), Value::True()));
        EXPECT_EQ(Value::True(), fixture.call(L"aliased", lhs.raw_value(),
                                              rhs.raw_value(), Value::False()));
    }

    TEST(AArch64Execution, ResumesInterpreterForStringAdditionSideExit)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def add(lhs, rhs):\n"
                               L"    return lhs + rhs\n");
        ASSERT_TRUE(fixture.jit_compile(L"add"));

        EXPECT_EQ(Value::from_smi(42), fixture.call(L"add", Value::from_smi(19),
                                                    Value::from_smi(23)));

        StackRoot<TValue<String>> lhs(
            fixture.thread(), string_value(fixture.thread(), L"hello "));
        StackRoot<TValue<String>> rhs(fixture.thread(),
                                      string_value(fixture.thread(), L"world"));
        Value result = fixture.call(L"add", lhs.value().raw_value(),
                                    rhs.value().raw_value());

        ASSERT_TRUE(has_native_layout<String>(result));
        EXPECT_STREQ(
            L"hello world",
            string_as_wchar_t(TValue<String>::from_value_assumed(result)));
    }

    TEST(AArch64Execution, CompilesPythonIdentityConditional)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                ASSERT_EQ(IRLevel::MachineSSA, graph.ir_level());
                ASSERT_TRUE(graph.is_published());
                EXPECT_EQ(3u, graph.blocks().size());
                EXPECT_TRUE(machine_ssa.empty());
                machine_ssa = format_ir(graph);
            }

            void on_machine_ir(const ControlFlowGraph &graph,
                               const EffectiveAssignments &assignments) override
            {
                ASSERT_EQ(IRLevel::Machine, graph.ir_level());
                ASSERT_TRUE(graph.is_published());
                EXPECT_FALSE(machine_ssa.empty());
                EXPECT_TRUE(machine.empty());
                machine = format_ir(graph, assignments);
                block_count = graph.blocks().size();
                for(const Block *block: graph.blocks())
                {
                    for(Instruction instruction: block->instructions())
                    {
                        switch(instruction.kind())
                        {
                            case InstructionKind::RegisterMove:
                                ++move_count;
                                break;
                            case InstructionKind::UnconditionalBranch:
                                ++machine_unconditional_branch_count;
                                break;
                            default:
                                break;
                        }
                    }
                }
            }

            void on_machine_code(const PublishedCode &code) override
            {
                EXPECT_FALSE(machine.empty());
                first_conditional_branch = first_conditional_branch_index(code);
                emitted_unconditional_branch_count =
                    unconditional_branch_count(code);
            }

            std::string machine_ssa;
            std::string machine;
            size_t block_count = 0;
            size_t move_count = 0;
            size_t machine_unconditional_branch_count = 0;
            size_t emitted_unconditional_branch_count = 0;
            size_t first_conditional_branch = 0;
        };

        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def choose(a, b, c, d):\n"
                               L"    if a is b:\n"
                               L"        return c\n"
                               L"    return d\n");
        Observer observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"choose", JitCompilerOptions{&observer}));
        EXPECT_EQ(std::string::npos, observer.machine_ssa.find('@'));
        EXPECT_NE(std::string::npos, observer.machine_ssa.find("cond_br %"));
        EXPECT_NE(std::string::npos, observer.machine.find(" = mov x"));
        EXPECT_EQ(std::string::npos,
                  observer.machine.find(" = load [fp + 16]"));
        EXPECT_EQ(3u, observer.block_count);
        EXPECT_EQ(2u, observer.move_count);
        EXPECT_EQ(0u, observer.machine_unconditional_branch_count);
        EXPECT_EQ(0u, observer.emitted_unconditional_branch_count);
        EXPECT_EQ(1u, observer.first_conditional_branch);

        Value if_true = Value::from_smi(19);
        Value if_false = Value::from_smi(23);
        EXPECT_EQ(if_true, fixture.call(L"choose", Value::None(), Value::None(),
                                        if_true, if_false));
        EXPECT_EQ(if_false, fixture.call(L"choose", Value::None(),
                                         Value::True(), if_true, if_false));
    }

    TEST(AArch64Execution, MaterializesFusedIsComparisonUsedByEdge)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_code(const PublishedCode &code) override
            {
                first_conditional_branch = first_conditional_branch_index(code);
            }

            size_t first_conditional_branch = 0;
        };

        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def choose(a, b, c):\n"
                               L"    distinct = a is not b\n"
                               L"    if distinct:\n"
                               L"        return distinct\n"
                               L"    return c\n");
        Observer observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"choose", JitCompilerOptions{&observer}));
        EXPECT_EQ(4u, observer.first_conditional_branch);

        Value fallback = Value::from_smi(23);
        EXPECT_EQ(fallback, fixture.call(L"choose", Value::None(),
                                         Value::None(), fallback));
        EXPECT_EQ(Value::True(), fixture.call(L"choose", Value::None(),
                                              Value::True(), fallback));
    }

    TEST(AArch64Execution, WideSideExitRecoversPermutedArguments)
    {
        for(uint32_t arity: {11u, 12u})
        {
            SCOPED_TRACE(arity);
            PythonJitExecutionFixture fixture;
            std::wstring source = L"def consume(x): return x\n"
                                  L"def wide(a,b,c,d,e,f,g,h,i,j,k";
            if(arity == 12)
                source += L",last";
            source += LR"():
    tmp = i
    i = j
    j = tmp
    tmp = h
    h = k
    k = tmp
    return consume(k)
def caller():
    return 100 + wide(0,1,2,3,4,5,6,7,8,9,10)";
            if(arity == 12)
                source += L",11";
            source += L")\n";
            fixture.execute_module(source.c_str());
            ASSERT_TRUE(fixture.jit_compile(L"wide"));

            struct Observation
            {
                CodeObject *caller;
                CodeObject *wide;
                int exits = 0;
            } state{fixture.code_object(L"caller"),
                    fixture.code_object(L"wide")};
            VirtualMachine &vm = *fixture.thread()->get_machine();
            vm.set_safepoint_callback_for_testing(
                [](void *opaque, ThreadState *, Value, Value *fp,
                   CodeObject *code, uint32_t offset,
                   const PublishedFrameState &frame) {
                    auto &state = *static_cast<Observation *>(opaque);
                    // Inspect the exit before the resumed call can poll again.
                    if(code != state.wide ||
                       Bytecode(code->code[offset]) != Bytecode::LdaGlobalTo)
                        return;
                    ++state.exits;
                    Value *bridge = decode_frame_payload_ptr<Value *>(
                        fp[FrameHeaderPreviousFpOffset]);
                    ASSERT_EQ(&cl_resume_jit_from_side_exit,
                              decode_frame_payload_ptr<const char *>(
                                  fp[FrameHeaderCompiledReturnPcOffset]));
                    Value *adapter = decode_frame_payload_ptr<Value *>(
                        bridge[FrameHeaderPreviousFpOffset]);
                    ASSERT_EQ(&cl_resume_interpreter_from_jit,
                              decode_frame_payload_ptr<const char *>(
                                  bridge[FrameHeaderCompiledReturnPcOffset]));
                    Value *caller_fp = decode_frame_payload_ptr<Value *>(
                        adapter[FrameHeaderPreviousFpOffset]);
                    ASSERT_EQ(state.caller,
                              caller_fp[FrameHeaderCodeObjectOffset]
                                  .get_ptr<CodeObject>());
                    Value *low = state.caller->interpreter_frame_low(caller_fp);
                    EXPECT_EQ(code->interpreter_frame_pointer(low), adapter);
                    EXPECT_EQ(adapter - FrameAboveFpSlots - 4, bridge);
                    EXPECT_EQ(code->interpreter_frame_pointer(bridge), fp);
                    EXPECT_EQ(code->interpreter_frame_low(fp),
                              frame.frame_low());
                    // A cycle between stack arguments and an exchange across
                    // the register boundary must both survive the exit.
                    constexpr std::array expected{0, 1,  2, 3, 4, 5,
                                                  6, 10, 9, 8, 7, 11};
                    for(uint32_t i = 0;
                        i < code->function_signature.n_parameters; ++i)
                        EXPECT_EQ(Value::from_smi(expected[i]),
                                  fp[parameter_register(i)])
                            << i;
                },
                &state);
            vm.start_forcing_safepoints(
                SafepointAction::ExplicitFullCollection);
            EXPECT_EQ(Value::from_smi(107), fixture.call(L"caller"));
            vm.stop_forcing_safepoints();
            vm.set_safepoint_callback_for_testing(nullptr, nullptr);
            EXPECT_EQ(1, state.exits);
        }
    }

    // A native probe under the interpreter provides a real outermost return
    // boundary for the collector while the test caller is suspended.
    static Value call_interpreted_from_jit(ThreadState *thread, Value function)
    {
        CodeObject *code =
            native_cast<Function>(function)->code_object.extract();
        std::array<Value, 12> args{};
        const uint32_t arity = code->function_signature.n_parameters;
        if(arity > args.size())
            fatal("test caller has too few argument slots");
        for(uint32_t i = 0; i < arity; ++i)
            args[i] = Value::from_smi(i + 1);
        return cl_test_call_interpreted(
            function, args.data(), code->function_signature.argument_bytes,
            code->jit_call_entry.bits(), nullptr, thread);
    }

    TEST(AArch64Execution, WideSideExitRestoresCompiledCallerStackPointer)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(
            L"def consume(x): return x\n"
            L"def wide(a,b,c,d,e,f,g,h,i): return consume(i)\n");
        ASSERT_TRUE(fixture.jit_compile(L"wide"));
        // The probe checks SP immediately after returning from the JIT entry.
        ThreadState *thread = fixture.thread();
        StackRoot<TValue<Function>> probe(
            thread, make_intrinsic_function(thread->get_machine(),
                                            call_interpreted_from_jit)
                        .value());
        EXPECT_EQ(Value::from_smi(9),
                  thread->call_clovervm_function(
                      probe.value(), fixture.function(L"wide").raw_value()));
    }

    TEST(AArch64Execution, JitToInterpreterRebuildsBoundVector)
    {
        PythonJitExecutionFixture fixture;
        std::wstring source;
        for(int n = 0; n <= 12; ++n)
        {
            source += L"def f" + std::to_wstring(n) + L"(";
            for(int i = 0; i < n; ++i)
                source += (i ? L", p" : L"p") + std::to_wstring(i);
            source += L"): return 0";
            for(int i = 0; i < n; ++i)
                source += L" + p" + std::to_wstring(i) + L" * " +
                          std::to_wstring(i + 1);
            source += L"\n";
        }
        fixture.execute_module(source.c_str());
        ThreadState *thread = fixture.thread();
        StackRoot<TValue<Function>> probe(
            thread, make_intrinsic_function(thread->get_machine(),
                                            call_interpreted_from_jit)
                        .value());
        int expected = 0;
        for(int n = 0; n <= 12; ++n)
        {
            SCOPED_TRACE(n);
            expected += n * n;
            const std::wstring name = L"f" + std::to_wstring(n);
            EXPECT_EQ(
                Value::from_smi(expected),
                thread->call_clovervm_function(
                    probe.value(), fixture.function(name.c_str()).raw_value()));
        }
    }

    TEST(AArch64Execution, JitToInterpreterCollectsAtClosureEntry)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def make(offset):
    def f(a,b,c,d,e,f,g,h,i):
        return i if a is i and offset == 42 else None
    return f
target = make(42)
)");
        ThreadState *thread = fixture.thread();
        TValue<Function> probe =
            make_intrinsic_function(
                thread->get_machine(),
                [](ThreadState *thread, Value function) -> Value {
                    CodeObject *code =
                        native_cast<Function>(function)->code_object.extract();
                    StackRoot<TValue<Float>> value(
                        thread, thread->make_object_value<Float>(42.0));
                    const int64_t original = value.raw_value().as.integer;
                    std::array<Value, 10> args;
                    args.fill(Value::None());
                    args[0] = args[8] = value.raw_value();
                    thread->get_machine()->request_collection(
                        CollectionKind::Full);
                    Value result = cl_test_call_interpreted(
                        function, args.data(),
                        code->function_signature.argument_bytes,
                        code->jit_call_entry.bits(), nullptr, thread);
                    EXPECT_NE(original, value.raw_value().as.integer);
                    EXPECT_EQ(value.raw_value(), result);
                    return result;
                })
                .value();
        Value result = thread->call_clovervm_function(
            probe, fixture.function(L"target").raw_value());
        EXPECT_TRUE(has_native_layout<Float>(result));
        EXPECT_EQ(nullptr, thread->published_walk());
    }

    TEST(AArch64Execution, EntersJitThroughCachedArityThunk)
    {
        for(uint32_t arity = 0; arity <= 16; ++arity)
        {
            PythonJitExecutionFixture fixture;
            std::wstring source = L"def f(";
            for(uint32_t index = 0; index < arity; ++index)
            {
                if(index != 0)
                {
                    source += L", ";
                }
                source += L"p" + std::to_wstring(index);
            }
            source += L"): return ";
            source += arity == 0 ? L"17\n"
                                 : L"p" + std::to_wstring(arity - 1) + L"\n";
            source += L"def invoke(): return f(";
            Value expected = Value::from_smi(17);
            for(uint32_t index = 0; index < arity; ++index)
            {
                if(index != 0)
                {
                    source += L", ";
                }
                source += std::to_wstring(100 + index);
                expected = Value::from_smi(100 + index);
            }
            source += L")\n";

            fixture.execute_module(source.c_str());
            ASSERT_TRUE(fixture.jit_compile(L"f")) << "arity " << arity;
            const CodeObject *code = fixture.code_object(L"f");
            EXPECT_EQ(code->get_jit_code()->entry(), code->jit_call_entry);
            EXPECT_EQ(
                select_aarch64_interpreter_tail_jit_entry_thunk(arity).bits(),
                reinterpret_cast<uintptr_t>(code->interpreter_call_entry));
            fixture.thread()->get_machine()->clear_safepoint_request();
            fixture.thread()->set_trace_interpreter_instructions(true);
            testing::internal::CaptureStderr();
            Value result = fixture.call(L"invoke");
            std::string trace = testing::internal::GetCapturedStderr();
            fixture.thread()->set_trace_interpreter_instructions(false);
            EXPECT_EQ(expected, result) << "arity " << arity;
            EXPECT_NE(std::string::npos, trace.find(">>> enter invoke\n"));
            EXPECT_EQ(std::string::npos, trace.find(">>> enter f\n")) << arity;
        }
    }

    TEST(AArch64Execution, PreservesSSAMovesThroughEmission)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        CodeObject *code = context.compile_file(L"pass\n");
        code->function_signature.n_parameters = 1;
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        Block *entry = builder.emplace_block();
        auto argument = builder.emplace_parameter<ParameterInstruction>(entry);
        auto fp = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_parameter<ParameterInstruction>(entry);
        auto constant = builder.emplace_instruction<ConstF64Instruction>(
            entry, std::bit_cast<uint64_t>(2.5));
        auto number = builder.emplace_instruction<MovF64Instruction>(
            entry, F64Ref(constant));
        auto pointer = builder.emplace_instruction<MovPointerInstruction>(
            entry, PointerRef(fp));
        auto result = builder.emplace_instruction<MovInstruction>(
            entry, TaggedValueRef(argument));
        builder.emplace_instruction<ReturnInstruction>(
            entry, TaggedValueRef(result), PointerRef(pointer));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints);
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph,
                                               constraints.value());
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        const auto &ids = output.graph->normal_entry_block()->instruction_ids();
        for(InstructionId id: {number.id(), pointer.id(), result.id()})
        {
            EXPECT_NE(ids.end(), std::ranges::find(ids, id));
        }
        CodeCache cache;
        ASSERT_TRUE(emit_aarch64_from_cfg(*output.graph, assignments, cache,
                                          no_runtime_targets()));
    }

    TEST(AArch64Execution, EmitsExplicitMachineCopiesWithoutAssignments)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        Block *loop = builder.emplace_block();
        constexpr StackOffset incoming(32);
        constexpr StackOffset spill(-256);
        auto append = [&](PhysicalRegister saved, PhysicalRegister temporary) {
            builder.emplace_instruction<RegisterLoadStackInstruction>(
                entry, incoming, saved);
            builder.emplace_instruction<RegisterMoveInstruction>(
                entry, temporary, saved);
            builder.emplace_instruction<RegisterMoveInstruction>(
                entry, temporary, temporary);
            builder.emplace_instruction<RegisterStoreStackInstruction>(
                entry, spill, temporary);
        };
        append({RegisterClass::GPR, 16}, {RegisterClass::GPR, 17});
        append({RegisterClass::SIMD, 30}, {RegisterClass::SIMD, 31});

        // This encoding-only graph falls through to a loop so neither
        // terminator needs an assigned operand. Never execute it.
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, loop));
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            loop, builder.make_block_edge(loop, loop));
        ControlFlowGraph *graph = builder.finalize();
        const EffectiveAssignments locations({}, {}, FrameLayout(3, 32, 0));
        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        const auto *code =
            reinterpret_cast<const uint32_t *>(emission.value().entry().bits());
        EXPECT_EQ(0xa9bf7bfdu, code[0]);  // stp x29, x30, [sp, #-16]!
        const auto *body = code + 3;      // frame record and spill reservation
        EXPECT_EQ(0xf94013b0u, instruction_at(body, 0));  // ldr x16, [x29, #32]
        EXPECT_EQ(0xaa1003f1u, instruction_at(body, 1));  // mov x17, x16
        EXPECT_EQ(0xaa1103f1u, instruction_at(body, 2));  // mov x17, x17
        EXPECT_EQ(0xf81003b1u,
                  instruction_at(body, 3));  // stur x17, [x29, #-256]
        EXPECT_EQ(0xfd4013beu, instruction_at(body, 4));  // ldr d30, [x29, #32]
        EXPECT_EQ(0x1e6043dfu, instruction_at(body, 5));  // fmov d31, d30
        EXPECT_EQ(0x1e6043ffu, instruction_at(body, 6));  // fmov d31, d31
        EXPECT_EQ(0xfc1003bfu,
                  instruction_at(body, 7));  // stur d31, [x29, #-256]
    }

    TEST(AArch64Execution, EmitsManagedFrameRelativeStackTransfers)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        constexpr StackOffset incoming(32);
        constexpr StackOffset local(-8);
        builder.emplace_instruction<RegisterLoadStackInstruction>(entry,
                                                                  incoming, x1);
        builder.emplace_instruction<RegisterStoreStackInstruction>(entry, local,
                                                                   x1);
        builder.emplace_instruction<RegisterLoadStackInstruction>(entry, local,
                                                                  x0);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(parameter.id(), PhysicalLocation::reg(x0));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph, FrameLayout(3, 1, 0));
        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        const auto *code =
            reinterpret_cast<const uint32_t *>(emission.value().entry().bits());
        EXPECT_EQ(0xa9bf7bfdu, code[0]);  // stp x29, x30, [sp, #-16]!
        const auto *body = code + 3;      // frame record and spill reservation
        EXPECT_EQ(0xf94013a1, instruction_at(body, 0));
        EXPECT_EQ(0xf81f83a1, instruction_at(body, 1));
        EXPECT_EQ(0xf85f83a0, instruction_at(body, 2));
        EXPECT_EQ(0x910003bfu, body[3]);  // mov sp, x29
        EXPECT_EQ(0xa8c17bfdu, body[4]);  // ldp x29, x30, [sp], #16
        EXPECT_EQ(0xd65f03c0u, body[5]);  // ret
    }

    TEST(AArch64Execution, EmitsF64ArithmeticAndStackTransfers)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        ParameterInstruction return_value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterF64Instruction parameter =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        constexpr StackOffset incoming(32);
        constexpr StackOffset local(-8);
        builder.emplace_instruction<RegisterLoadStackInstruction>(entry,
                                                                  incoming, v1);
        AddF64Instruction add = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(parameter), F64Ref(parameter));
        SubF64Instruction subtract =
            builder.emplace_instruction<SubF64Instruction>(entry, F64Ref(add),
                                                           F64Ref(parameter));
        MulF64Instruction multiply =
            builder.emplace_instruction<MulF64Instruction>(
                entry, F64Ref(subtract), F64Ref(add));
        DivF64Instruction divide =
            builder.emplace_instruction<DivF64Instruction>(
                entry, F64Ref(multiply), F64Ref(add));
        MovF64Instruction move = builder.emplace_instruction<MovF64Instruction>(
            entry, F64Ref(divide));
        builder.emplace_instruction<RegisterStoreStackInstruction>(entry, local,
                                                                   v5);
        builder.emplace_instruction<RegisterLoadStackInstruction>(entry, local,
                                                                  v0);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(return_value));
        ControlFlowGraph *graph = builder.finalize();

        HandAssignedLocations occurrences;
        occurrences.assign_result(return_value.id(), PhysicalLocation::reg(x0));
        occurrences.assign_result(parameter.id(), PhysicalLocation::reg(v1));
        occurrences.assign_result(add.id(), PhysicalLocation::reg(v2));
        occurrences.assign_result(subtract.id(), PhysicalLocation::reg(v3));
        occurrences.assign_result(multiply.id(), PhysicalLocation::reg(v4));
        occurrences.assign_result(divide.id(), PhysicalLocation::reg(v4));
        occurrences.assign_result(move.id(), PhysicalLocation::reg(v5));
        const EffectiveAssignments locations =
            std::move(occurrences).finish(*graph, FrameLayout(3, 1, 0));
        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*graph, locations, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        const auto *code =
            reinterpret_cast<const uint32_t *>(emission.value().entry().bits());
        EXPECT_EQ(0xa9bf7bfdu, code[0]);  // stp x29, x30, [sp, #-16]!
        const auto *body = code + 3;      // frame record and spill reservation
        EXPECT_EQ(0xfd4013a1u, instruction_at(body, 0));
        EXPECT_EQ(0x1e612822u, instruction_at(body, 1));
        EXPECT_EQ(0x1e613843u, instruction_at(body, 2));
        EXPECT_EQ(0x1e620864u, instruction_at(body, 3));
        EXPECT_EQ(0x1e621884u, instruction_at(body, 4));
        EXPECT_EQ(0x1e604085u, instruction_at(body, 5));
        EXPECT_EQ(0xfc1f83a5u, instruction_at(body, 6));
        EXPECT_EQ(0xfc5f83a0u, instruction_at(body, 7));
        EXPECT_EQ(0x910003bfu, body[8]);   // mov sp, x29
        EXPECT_EQ(0xa8c17bfdu, body[9]);   // ldp x29, x30, [sp], #16
        EXPECT_EQ(0xd65f03c0u, body[10]);  // ret
    }

    TEST(AArch64Execution, EntryPollMapsOnlyLiveBoundArgumentsAndFunction)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope active(context.thread());
        CodeObject *code = context.compile_file(L"pass\n");
        code->function_signature.n_parameters = 11;
        code->n_freevars = 1;
        code->n_locals = 1;
        CompilationSession session{*context.thread()};
        auto builder = GraphBuilder::core(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        Block *entry = builder.emplace_block();
        std::vector<TaggedValueRef> args;
        for(uint32_t i = 0; i < code->function_signature.n_parameters; ++i)
            args.emplace_back(
                builder.emplace_parameter<ParameterInstruction>(entry));
        auto fp = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_parameter<ParameterPointerInstruction>(entry);
        auto function = builder.emplace_parameter<ParameterInstruction>(entry);
        // Only x1, the tenth argument at FP + 24 and x20 reach the call.
        auto call = builder.emplace_instruction<NativeCallInstruction>(
            entry, std::array{args[1], args[9], TaggedValueRef(function)},
            NativeCallTarget{
                erase_trusted_handler_target(
                    +[](ThreadState *, Value a, Value, Value) { return a; }),
                ReentrantEffects});
        builder.emplace_instruction<ReturnInstruction>(
            entry, TaggedValueRef(call), PointerRef(fp));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &machine = *allocation.value().graph;
        ASSERT_EQ(2u, machine.reference_map_count());
        const Instruction poll =
            machine.normal_entry_block()->instruction_at(0);
        ASSERT_EQ(InstructionKind::PollWithRefMap, poll.kind());
        const auto roots = machine.reference_map(poll.reference_map_id());
        const std::array expected{
            ResolvedLocation::reg(x1), ResolvedLocation::stack(StackOffset(24)),
            ResolvedLocation::reg({RegisterClass::GPR, 20})};
        EXPECT_TRUE(std::ranges::is_permutation(roots, expected));
    }

    TEST(AArch64Execution, EntryPollAndLoopBackedgeHaveDistinctRoots)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *loop = builder.emplace_block();
        Block *exit = builder.emplace_block();
        builder.set_loop_depth(loop, 1);
        TaggedValueRef callable(
            builder.emplace_parameter<ParameterInstruction>(entry));
        auto call = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, callable, std::span<const TaggedValueRef>{}, target.get(),
            BytecodePCOffset{7});
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, loop,
                                           std::array{ProgramValueRef(call)}));
        auto condition = builder.emplace_parameter<ParameterInstruction>(loop);
        auto stop =
            builder.emplace_instruction<ConstInstruction>(loop, Value::False());
        builder.emplace_instruction<PollInstruction>(loop);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            loop, TaggedValueRef(condition),
            builder.make_block_edge(loop, loop,
                                    std::array{ProgramValueRef(stop)}),
            builder.make_block_edge(loop, exit));
        auto result =
            builder.emplace_instruction<ConstInstruction>(exit, Value::None());
        builder.emplace_instruction<BareReturnInstruction>(
            exit, TaggedValueRef(result));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &machine = *allocation.value().graph;
        ASSERT_EQ(3u, machine.reference_map_count());
        const Instruction poll =
            machine.normal_entry_block()->instruction_at(0);
        ASSERT_EQ(InstructionKind::PollWithRefMap, poll.kind());
        EXPECT_TRUE(machine.reference_map(poll.reference_map_id()).empty());
        const Instruction backedge = loop->instruction_at(1);
        ASSERT_EQ(InstructionKind::PollWithRefMap, backedge.kind());
        EXPECT_NE(poll.reference_map_id(), backedge.reference_map_id());
        EXPECT_FALSE(
            machine.reference_map(backedge.reference_map_id()).empty());
    }

    TEST(AArch64Execution, SafepointingNativeCallSpillsLiveCallerRoot)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{TaggedValueRef(value)};
        auto target = erase_trusted_handler_target(
            +[](ThreadState *, Value input) { return input; });
        builder.emplace_instruction<NativeCallInstruction>(
            entry, args,
            NativeCallTarget{target, TrustedHandlerEffects::MayEnterSafepoint |
                                         TrustedHandlerEffects::MayRaise});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        ASSERT_EQ(1u, machine.reference_map_count());
        const Instruction call = entry->instruction_at(0);
        ASSERT_EQ(InstructionKind::NativeCallWithRefMap, call.kind());
        const auto roots = machine.reference_map(call.reference_map_id());
        ASSERT_EQ(1u, roots.size());
        ASSERT_FALSE(roots.front().is_register());
        EXPECT_EQ(StackOffset(-8), roots.front().stack());

        test_support::CacheAndPlatform fixture(16);
        auto emission = emit_aarch64_from_cfg(
            machine, output.assignments, *fixture.cache, no_runtime_targets());
        ASSERT_TRUE(emission);
        const auto maps = emission.value().reference_maps().entries();
        ASSERT_EQ(1u, maps.size());
        const auto offset =
            emission.value().entry().displacement_to(maps.front().pc);
        const void *resume =
            fixture.platform->last_slab->write_pointer_at(offset);
        EXPECT_EQ(0xf1000c1fu, instruction_at(resume, 0));  // cmp x0, #3
        EXPECT_EQ(0x10ffffd6u, instruction_at(resume, 2));  // adr x22, -8
        const ReferenceMapView map = decode_reference_map(maps.front().map);
        EXPECT_EQ(0u, map.register_mask);
        EXPECT_EQ(-1, map.highest_slot);
        ASSERT_EQ(1u, map.stack_bitmap.size());
        EXPECT_EQ(1u, map.stack_bitmap.front());
    }

    // Publish a constructed Core body behind a real function's vector entry.
    // Its arguments already have the callee's final parameter order.
    static void publish_managed_caller(PythonJitExecutionFixture &fixture,
                                       const wchar_t *name,
                                       CompilationSession &session,
                                       ControlFlowGraph &graph)
    {
        ThreadState &thread = *fixture.thread();
        CodeObject *source = fixture.code_object(name);
        ASSERT_TRUE(optimize_core_ir(session, graph));
        auto result = compile_to_aarch64(session, graph, thread.code_cache(),
                                         aarch64_jit_side_exit_target(), {});
        ASSERT_TRUE(result);
        PublishedCode compiled = std::move(result).value();
        source->publish_jit_code(thread.make_internal_raw<JitCodeObject>(
            thread.get_machine(), source, compiled.code(),
            select_aarch64_interpreter_tail_jit_entry_thunk(
                source->function_signature.n_parameters),
            compiled.constant_pool(), compiled.tagged_value_count(),
            compiled.encoded_code_size(), compiled.frame_layout(),
            compiled.take_reference_maps()));
    }

    TEST(AArch64Execution, SafepointingNativeCallRepairsSuspendedCallerRoot)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def caller(held): return None\n");
        ThreadState *thread = fixture.thread();
        CompilationSession session{*thread};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto held = builder.emplace_parameter<ParameterInstruction>(entry);
        auto collect = +[](ThreadState *thread, Value) {
            thread->get_machine()->request_collection(CollectionKind::Full);
            thread->poll_safepoint();
            return Value::None();
        };
        builder.emplace_instruction<NativeCallInstruction>(
            entry, std::array{TaggedValueRef(held)},
            NativeCallTarget{erase_trusted_handler_target(collect),
                             TrustedHandlerEffects::MayEnterSafepoint});
        // Return the caller's spill, independently of the native result.
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(held));
        ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
            fixture, L"caller", session, *builder.finalize()));

        StackRoot<TValue<Float>> expected(
            thread, thread->make_object_value<Float>(42.0));
        const int64_t before = expected.raw_value().as.integer;
        Value result = fixture.call(L"caller", expected.raw_value());
        ASSERT_NE(before, expected.raw_value().as.integer);
        EXPECT_EQ(expected.raw_value(), result);
    }

    TEST(AArch64Execution, NativeCallPropagatesExceptionsFromCompiledFrame)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def invoke(arg): return None
def broken(arg): return None
def check():
    error = ValueError("native")
    try:
        invoke(error)
    except ValueError as caught:
        return caught is error
    return False
def stop():
    try:
        invoke(None)
    except StopIteration:
        return True
    return False
def missing():
    try:
        broken(None)
    except SystemError as caught:
        return str(caught) == "exception marker without pending exception"
    return False
)");
        auto publish = [&](const wchar_t *name, NativeCallTarget target) {
            CompilationSession session{*fixture.thread()};
            auto builder = GraphBuilder::core(session);
            Block *entry = builder.emplace_block();
            auto arg = builder.emplace_parameter<ParameterInstruction>(entry);
            auto call = builder.emplace_instruction<NativeCallInstruction>(
                entry, std::array{TaggedValueRef(arg)}, target);
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(call));
            publish_managed_caller(fixture, name, session, *builder.finalize());
        };
        auto invoke = +[](ThreadState *thread, Value arg) {
            if(arg.is_smi())
                return arg;
            if(arg == Value::None())
                return thread->set_pending_stop_iteration_no_value();
            StackRoot<Value> error(thread, arg);
            thread->get_machine()->request_collection(CollectionKind::Full);
            thread->poll_safepoint();
            return thread->set_pending_exception_object(
                TValue<Exception>::from_value_assumed(error.value()));
        };
        ASSERT_NO_FATAL_FAILURE(
            publish(L"invoke", {erase_trusted_handler_target(invoke),
                                TrustedHandlerEffects::MayRaise |
                                    TrustedHandlerEffects::MayEnterSafepoint}));
        ASSERT_NO_FATAL_FAILURE(publish(
            L"broken", {erase_trusted_handler_target(cl_test_marker_without_lr),
                        TrustedHandlerEffects::MayRaise}));

        EXPECT_EQ(Value::from_smi(42),
                  fixture.call(L"invoke", Value::from_smi(42)));
        for(const wchar_t *name: {L"check", L"stop", L"missing"})
        {
            SCOPED_TRACE(name);
            EXPECT_EQ(Value::True(), fixture.call(name));
            ASSERT_FALSE(fixture.thread()->has_pending_exception());
        }
        EXPECT_TRUE(
            fixture.call(L"broken", Value::None()).is_exception_marker());
        ASSERT_TRUE(fixture.thread()->has_pending_exception());
        fixture.thread()->clear_pending_exception();
    }

    TEST(AArch64Execution, CheckNotImplementedExitsOnlyForSingleton)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(L"def guarded(actual): return 73\n");
        CompilationSession session{*fixture.thread()};
        auto builder = GraphBuilder::core(session);
        BytecodeStateTracker<ProgramValueRef> tracker(
            *fixture.code_object(L"guarded"));
        builder.set_bytecode_state_order(tracker.order());
        Block *entry = builder.emplace_block();
        auto actual = builder.emplace_parameter<ParameterInstruction>(entry);
        auto fp = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        auto lr = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        ProgramValueRef empty(
            builder.emplace_instruction<NotPresentInstruction>(entry));
        auto state = tracker.make_entry_state(
            std::array{ProgramValueRef(actual)},
            std::array{ProgramValueRef(fp), ProgramValueRef(lr)}, empty, empty,
            empty);
        auto snapshot = builder.emplace_instruction<SnapshotInstruction>(
            entry, tracker.snapshot_values(state, empty),
            bytecode_length(Bytecode::Enter));
        auto check =
            builder.emplace_instruction<CheckNotImplementedInstruction>(
                entry, TaggedValueRef(actual), SnapshotRef(snapshot));
        builder.emplace_instruction<ReturnInstruction>(
            entry, TaggedValueRef(check), PointerRef(fp));
        ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
            fixture, L"guarded", session, *builder.finalize()));

        EXPECT_EQ(Value::Ellipsis(),
                  fixture.call(L"guarded", Value::Ellipsis()));
        EXPECT_EQ(Value::from_smi(42),
                  fixture.call(L"guarded", Value::from_smi(42)));
        EXPECT_EQ(Value::from_smi(73),
                  fixture.call(L"guarded", Value::NotImplemented()));
    }

    TEST(AArch64Execution, ValueGuardChecksTaggedIdentityAcrossCollection)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(
            L"def guarded(actual, expected, fallback): return fallback\n"
            L"def collect(): pass\n");
        ThreadState *thread = fixture.thread();
        StackRoot<TValue<Float>> target(thread,
                                        thread->make_object_value<Float>(42.0));
        StackRoot<TValue<Float>> other(thread,
                                       thread->make_object_value<Float>(42.0));
        {
            CompilationSession session{*thread};
            auto builder = GraphBuilder::core(session);
            BytecodeStateTracker<ProgramValueRef> tracker(
                *fixture.code_object(L"guarded"));
            builder.set_bytecode_state_order(tracker.order());
            Block *entry = builder.emplace_block();
            auto actual =
                builder.emplace_parameter<ParameterInstruction>(entry);
            auto expected =
                builder.emplace_parameter<ParameterInstruction>(entry);
            auto fallback =
                builder.emplace_parameter<ParameterInstruction>(entry);
            auto fp =
                builder.emplace_parameter<ParameterPointerInstruction>(entry);
            auto lr =
                builder.emplace_parameter<ParameterPointerInstruction>(entry);
            ProgramValueRef empty(
                builder.emplace_instruction<NotPresentInstruction>(entry));
            auto state = tracker.make_entry_state(
                std::array{ProgramValueRef(actual), ProgramValueRef(expected),
                           ProgramValueRef(fallback)},
                std::array{ProgramValueRef(fp), ProgramValueRef(lr)}, empty,
                empty, empty);
            auto snapshot = builder.emplace_instruction<SnapshotInstruction>(
                entry, tracker.snapshot_values(state, empty),
                bytecode_length(Bytecode::Enter));

            // Both guards recover the same interpreter body on a mismatch.
            auto first = builder.emplace_instruction<ValueGuardInstruction>(
                entry, TaggedValueRef(actual), TaggedValueRef(expected),
                SnapshotRef(snapshot));
            auto constant = builder.emplace_instruction<ConstInstruction>(
                entry, builder.retain_and_pin_value(target.raw_value()));
            auto second = builder.emplace_instruction<ValueGuardInstruction>(
                entry, TaggedValueRef(first), TaggedValueRef(constant),
                SnapshotRef(snapshot));
            builder.emplace_instruction<ReturnInstruction>(
                entry, TaggedValueRef(second), PointerRef(fp));
            ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
                fixture, L"guarded", session, *builder.finalize()));
        }

        auto check = [&]() {
            const Value fallback = Value::from_smi(73);
            EXPECT_EQ(target.raw_value(),
                      fixture.call(L"guarded", target.raw_value(),
                                   target.raw_value(), fallback));
            EXPECT_EQ(fallback, fixture.call(L"guarded", target.raw_value(),
                                             other.raw_value(), fallback));
            EXPECT_EQ(fallback, fixture.call(L"guarded", other.raw_value(),
                                             other.raw_value(), fallback));
            EXPECT_FALSE(thread->has_pending_exception());
        };
        check();
        const int64_t before = target.raw_value().as.integer;
        thread->get_machine()->request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::None(), fixture.call(L"collect"));
        ASSERT_NE(before, target.raw_value().as.integer);
        check();
    }

    TEST(AArch64Execution, ManagedCallsPreserveStackForNextWideCall)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def caller(fn, value): pass
def last(a,b,c,d,e,f,g,h,i): return i
def through_exit(a,b,c,d,e,f,g,h,i): return consume(i)
def consume(value): return value
)");
        ASSERT_TRUE(fixture.jit_compile(L"through_exit"));
        CompilationSession session{*fixture.thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef fn(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef value(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef filler(builder.emplace_instruction<ConstInstruction>(
            entry, Value::None()));
        std::array arguments{filler, filler, filler, filler, filler,
                             filler, filler, filler, value};
        auto first =
            builder.emplace_instruction<IndirectManagedCallInstruction>(
                entry, fn, fn, arguments, BytecodePCOffset{7});
        // Both calls return to the same frame. The second one exits to
        // the interpreter before consuming the ninth parameter.
        arguments.back() = TaggedValueRef(first);
        auto second = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, fn, arguments,
            fixture.code_object(L"through_exit")->get_jit_code(),
            BytecodePCOffset{13});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(second));
        ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
            fixture, L"caller", session, *builder.finalize()));

        auto invoke = [&](const wchar_t *name, int n) {
            const Value input = Value::from_smi(n);
            EXPECT_EQ(input,
                      fixture.call(L"caller",
                                   fixture.function(name).raw_value(), input));
            EXPECT_FALSE(fixture.thread()->has_pending_exception());
        };
        ASSERT_FALSE(fixture.is_jit_compiled(L"last"));
        invoke(L"last", 41);
        ASSERT_TRUE(fixture.jit_compile(L"last"));
        invoke(L"last", 42);
        invoke(L"through_exit", 43);
    }

    TEST(AArch64Execution,
         PositionalCallRecoversArgumentsOnDirectTargetMismatch)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def subtract(a, b): return a - b
def caller(fn, x, y): return fn(y, x)
def alternate(a, b): return a * 100 + b
caller(subtract, 2, 6)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"subtract"));
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"caller", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.direct_calls);

        auto invoke = [&](const wchar_t *name) {
            return fixture.call(L"caller", fixture.function(name).raw_value(),
                                Value::from_smi(3), Value::from_smi(8));
        };
        EXPECT_EQ(Value::from_smi(5), invoke(L"subtract"));
        EXPECT_EQ(Value::from_smi(803), invoke(L"alternate"));
        EXPECT_EQ(Value::from_smi(5), invoke(L"subtract"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, PositionalCallGuardsDefaultsForSharedCode)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def make(value):
    def inner(x=value): return x
    return inner
first = make(41)
second = make(42)
def invoke(fn): return fn()
invoke(first)
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_EQ(fixture.code_object(L"first"),
                  fixture.code_object(L"second"));
        ASSERT_TRUE(fixture.jit_compile(L"first"));
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"invoke", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.direct_calls);
        EXPECT_EQ(
            Value::from_smi(41),
            fixture.call(L"invoke", fixture.function(L"first").raw_value()));
        EXPECT_EQ(
            Value::from_smi(42),
            fixture.call(L"invoke", fixture.function(L"second").raw_value()));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, MethodCallPreservesMutableDefaultAcrossMovingGC)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class A:
    def record(self, x, items=[]):
        items.append(x)
        return items
a = A()
def invoke(obj, x): return obj.record(x)
def collect(): pass
def before(): return invoke(a, 2)
def after():
    result = invoke(a, 3)
    assert result == [1, 2, 3]
    return result
original = invoke(a, 1)
def read(): return original
)");
        ThreadState *thread = fixture.thread();
        ASSERT_FALSE(thread->has_pending_exception());
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"invoke", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);
        StackRoot<> original(thread, fixture.call(L"read"));
        ASSERT_TRUE(original.raw_value().is_collectible_ptr());
        EXPECT_EQ(original.raw_value(), fixture.call(L"before"));
        const int64_t before = original.raw_value().as.integer;
        thread->get_machine()->request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::None(), fixture.call(L"collect"));
        ASSERT_NE(before, original.raw_value().as.integer);
        EXPECT_EQ(original.raw_value(), fixture.call(L"after"));
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(AArch64Execution, PositionalCallInvalidatesConstructorWithSameClass)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
class C:
    def __init__(self, x): self.value = x
def make(cls, x): return cls(x)
def probe(): return make(C, 7).value
def replacement(self, x): self.value = x + 10
def replace(): C.__init__ = replacement
probe()
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"make", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);
        EXPECT_EQ(Value::from_smi(7), fixture.call(L"probe"));
        ASSERT_EQ(Value::None(), fixture.call(L"replace"));
        const auto &cache =
            fixture.code_object(L"make")->inline_caches.function_call_caches[0];
        ASSERT_NE(nullptr, cache.guard.validity_cell);
        EXPECT_FALSE(cache.guard.validity_cell->is_valid());
        EXPECT_EQ(Value::from_smi(17), fixture.call(L"probe"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    template <typename... Args>
    static Value intrinsic_digits(ThreadState *, Args... args)
    {
        // Distinguish compiled dispatch from an interpreter fallback.
        bool from_jit = false;
        NativeStackWalk::from_native_safepoint().visit_frames(
            [&](Value *, const char *pc, const Value *, const Value *) {
                if(pc == &cl_resume_jit_from_intrinsic)
                    from_jit = true;
            });
        if(!from_jit)
            return Value::None();
        int64_t digits = 0;
        ((digits = digits * 10 + args.get_smi()), ...);
        return Value::from_smi(digits);
    }

    TEST(AArch64Execution, JitCallsIntrinsicAtEveryArity)
    {
        auto check = []<typename... Args>(
                         Value (*target)(ThreadState *, Args...)) {
            SCOPED_TRACE(sizeof...(Args));
            PythonJitExecutionFixture fixture;
            std::wstring source = L"def caller(fn): return fn(";
            int expected = 0;
            for(size_t i = 1; i <= sizeof...(Args); ++i)
            {
                if(i > 1)
                    source += L", ";
                source += std::to_wstring(i);
                expected = expected * 10 + int(i);
            }
            source += L")\n";
            fixture.execute_module(source.c_str());
            StackRoot<TValue<Function>> fn(
                fixture.thread(),
                make_intrinsic_function(fixture.thread()->get_machine(), target)
                    .value());
            EXPECT_EQ(Value::None(), fixture.call(L"caller", fn.raw_value()));

            ManagedCallObserver observer;
            ASSERT_TRUE(
                fixture.jit_compile(L"caller", JitCompilerOptions{&observer}));
            ASSERT_EQ(1u, observer.indirect_calls);
            EXPECT_EQ(Value::from_smi(expected),
                      fixture.call(L"caller", fn.raw_value()));
        };
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    check(static_cast<IntrinsicFunction##n>(intrinsic_digits));
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
    }

    TEST(AArch64Execution,
         JitIntrinsicReentryMovesCallerRootAndPropagatesException)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
import gc
def caller(fn, callback, held):
    fn(callback)
    return held

def collect(): gc.collect()
error = ValueError("from callback")
def fail():
    gc.collect()
    raise error

def invoke(fn):
    try:
        caller(fn, fail, None)
    except ValueError as caught:
        return caught is error
    return False
)");
        ThreadState *thread = fixture.thread();
        auto reenter = [](ThreadState *thread, Value callback) {
            return thread->call_clovervm_function(
                TValue<Function>::from_value_assumed(callback));
        };
        StackRoot<TValue<Function>> fn(
            thread,
            make_intrinsic_function(thread->get_machine(), +reenter).value());
        auto call = [&](Value held) {
            return fixture.call(L"caller", fn.raw_value(),
                                fixture.function(L"collect").raw_value(), held);
        };
        ASSERT_EQ(Value::None(), call(Value::None()));
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"caller", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);

        StackRoot<TValue<Float>> held(thread,
                                      thread->make_object_value<Float>(42.0));
        const int64_t before = held.raw_value().as.integer;
        Value result = call(held.raw_value());
        ASSERT_NE(before, held.raw_value().as.integer);
        EXPECT_EQ(held.raw_value(), result);
        EXPECT_EQ(Value::True(), fixture.call(L"invoke", fn.raw_value()));
        EXPECT_FALSE(thread->has_pending_exception());
    }

    template <typename... Args>
    static clover_handle extension_digits(clover_context *ctx, Args... args)
    {
        static constexpr const char *labels[][2] = {
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    {&cl_resume_interpreter_from_extension##n,                                 \
     &cl_resume_jit_from_extension##n},
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
        };
        const auto &[interpreted, compiled] = labels[sizeof...(Args)];
        int entry = 0;
        NativeStackWalk::from_native_safepoint().visit_frames(
            [&](Value *, const char *pc, const Value *, const Value *) {
                if(pc == interpreted)
                    entry = 1;
                if(pc == compiled)
                    entry = 2;
            });
        // The leading digit distinguishes both adapters and bytecode fallback.
        int64_t digits = entry;
        ((digits = digits * 10 + resolve_handle(args).get_smi()), ...);
        return allocate_handle(ctx, Value::from_smi(digits));
    }

    TEST(AArch64Execution, ExtensionAdaptersPassHandlesAtEveryArity)
    {
        auto check = []<typename... Args>(
                         clover_handle (*target)(clover_context *, Args...)) {
            SCOPED_TRACE(sizeof...(Args));
            PythonJitExecutionFixture fixture;
            std::wstring source = L"def caller(fn): return fn(";
            int interpreted = 1, compiled = 2;
            for(size_t i = 1; i <= sizeof...(Args); ++i)
            {
                if(i > 1)
                    source += L", ";
                source += std::to_wstring(i);
                interpreted = interpreted * 10 + int(i);
                compiled = compiled * 10 + int(i);
            }
            source += L")\n";
            fixture.execute_module(source.c_str());
            ThreadState *thread = fixture.thread();
            StackRoot<TValue<Function>> fn(
                thread,
                make_extension_function(
                    thread->get_machine(), interned_string(thread, L"digits"),
                    target, Optional<TValue<String>>::none())
                    .value());
            EXPECT_EQ(Value::from_smi(interpreted),
                      fixture.call(L"caller", fn.raw_value()));
            ASSERT_TRUE(fixture.jit_compile(L"caller"));
            EXPECT_EQ(Value::from_smi(compiled),
                      fixture.call(L"caller", fn.raw_value()));
        };
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    check(static_cast<clover_extension_fn_##n>(extension_digits));
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
    }

    TEST(AArch64Execution, ExtensionHandlesSurviveCollectionAndExceptions)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
import gc
def caller(fn, callback, arg): return fn(callback, arg)
def collect(): gc.collect()
error = ValueError("from extension callback")
def fail():
    gc.collect()
    raise error
def invoke(fn):
    try:
        caller(fn, fail, None)
    except ValueError as caught:
        return caught is error
    return False
)");
        auto reenter = [](clover_context *ctx, clover_handle callback,
                          clover_handle arg) {
            clover_handle local = allocate_handle(ctx, resolve_handle(arg));
            while(!ctx->current_chunk)
                allocate_handle(ctx, Value::None());
            clover_handle overflow = allocate_handle(ctx, resolve_handle(arg));

            Value result = ctx->thread->call_clovervm_function(
                TValue<Function>::from_value_assumed(resolve_handle(callback)));
            if(result.is_exception_marker())
                return allocate_handle(ctx, result);
            EXPECT_EQ(resolve_handle(arg), resolve_handle(local));
            EXPECT_EQ(resolve_handle(arg), resolve_handle(overflow));
            return arg;
        };
        ThreadState *thread = fixture.thread();
        StackRoot<TValue<Function>> fn(
            thread,
            make_extension_function(thread->get_machine(),
                                    interned_string(thread, L"reenter"),
                                    +reenter, Optional<TValue<String>>::none())
                .value());
        auto check = [&] {
            StackRoot<TValue<Float>> held(
                thread, thread->make_object_value<Float>(42.0));
            const int64_t before = held.raw_value().as.integer;
            Value result = fixture.call(
                L"caller", fn.raw_value(),
                fixture.function(L"collect").raw_value(), held.raw_value());
            ASSERT_NE(before, held.raw_value().as.integer);
            EXPECT_EQ(held.raw_value(), result);
            EXPECT_EQ(Value::True(), fixture.call(L"invoke", fn.raw_value()));
            EXPECT_FALSE(thread->has_pending_exception());
        };
        check();
        ManagedCallObserver observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"caller", JitCompilerOptions{&observer}));
        ASSERT_EQ(1u, observer.indirect_calls);
        check();
    }

    TEST(AArch64Execution, ExceptionCrossesDirectAndIndirectManagedCalls)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def outer(fn): return inner(fn)
def inner(fn): return fn()

calls = []
error = ValueError("from leaf")
def leaf():
    calls.append(1)
    raise error

def run(): return protected(len(calls))
def protected(before):
    try:
        outer(leaf)
    except ValueError as caught:
        return caught is error and len(calls) == before + 1
    return False
run()
)");
        ASSERT_FALSE(fixture.thread()->has_pending_exception());

        // Compile inside out so outer targets compiled inner directly,
        // while inner still dispatches through leaf's entry.
        ManagedCallObserver inner;
        ASSERT_TRUE(fixture.jit_compile(L"inner", JitCompilerOptions{&inner}));
        ASSERT_EQ(1u, inner.indirect_calls);
        ManagedCallObserver outer;
        ASSERT_TRUE(fixture.jit_compile(L"outer", JitCompilerOptions{&outer}));
        ASSERT_EQ(1u, outer.direct_calls);

        auto check = [&]() {
            EXPECT_EQ(Value::True(), fixture.call(L"run"));
            ASSERT_FALSE(fixture.thread()->has_pending_exception());

            // Without run's handler, the native entry adapter catches it.
            Value result =
                fixture.call(L"outer", fixture.function(L"leaf").raw_value());
            EXPECT_TRUE(result.is_exception_marker());
            EXPECT_TRUE(fixture.thread()->has_pending_exception());
            fixture.thread()->clear_pending_exception();
        };
        ASSERT_FALSE(fixture.is_jit_compiled(L"leaf"));
        ASSERT_NO_FATAL_FAILURE(check());
        // The compiled leaf side-exits before executing the Python body.
        ASSERT_TRUE(fixture.jit_compile(L"leaf"));
        ASSERT_NO_FATAL_FAILURE(check());

        // The protected call must resume in the interpreter before outer
        // runs, preserving the handler's local and executing leaf once.
        ASSERT_TRUE(fixture.jit_compile(L"protected"));
        EXPECT_EQ(Value::True(), fixture.call(L"run"));
        EXPECT_FALSE(fixture.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, IndirectManagedCallRecoversSelectedClosure)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def caller(fn): pass
def make(value):
    def read(): return value
    return read
a = make(41)
b = make(42)
)");
        ASSERT_EQ(fixture.code_object(L"a"), fixture.code_object(L"b"));
        CompilationSession session{*fixture.thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef function(
            builder.emplace_parameter<ParameterInstruction>(entry));
        auto call = builder.emplace_instruction<IndirectManagedCallInstruction>(
            entry, function, function, std::span<const TaggedValueRef>{},
            BytecodePCOffset{7});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
            fixture, L"caller", session, *builder.finalize()));

        auto check = [&]() {
            EXPECT_EQ(
                Value::from_smi(41),
                fixture.call(L"caller", fixture.function(L"a").raw_value()));
            EXPECT_EQ(
                Value::from_smi(42),
                fixture.call(L"caller", fixture.function(L"b").raw_value()));
        };
        ASSERT_FALSE(fixture.is_jit_compiled(L"a"));
        check();
        ASSERT_TRUE(fixture.jit_compile(L"a"));
        ASSERT_TRUE(fixture.is_jit_compiled(L"b"));
        check();
    }

    TEST(AArch64Execution, DirectManagedCallKeepsExactTargetUntilCallerDies)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def loop(n, value):
    while n:
        n -= 1
    return value
loop(2, None)
def collect(): pass
)");
        ThreadState *thread = fixture.thread();
        VirtualMachine &vm = *thread->get_machine();
        auto collect = [&] {
            vm.request_collection(CollectionKind::Full);
            EXPECT_EQ(Value::None(), fixture.call(L"collect"));
            EXPECT_FALSE(vm.safepoint_requests().requested(
                SafepointAction::ExplicitFullCollection));
        };

        auto version = compile_jit_code(*thread, *fixture.code_object(L"loop"));
        ASSERT_TRUE(version);
        const MachineAddress target = version.value()->entry();
        const auto maps = version.value()->reference_maps().entries();
        ASSERT_EQ(1u, maps.size());
        const MachineAddress poll = maps.front().pc;
        {
            StackHeapRoot<JitCodeObject> caller(thread);
            {
                StackHeapRoot<JitCodeObject> callee(thread, version.value());
                CompilationSession session{*thread};
                auto builder = GraphBuilder::core(session);
                Block *entry = builder.emplace_block();
                TaggedValueRef n(
                    builder.emplace_parameter<ParameterInstruction>(entry));
                TaggedValueRef value(
                    builder.emplace_parameter<ParameterInstruction>(entry));
                auto call =
                    builder.emplace_instruction<DirectManagedCallInstruction>(
                        entry, n, std::array{n, value}, callee.get(),
                        BytecodePCOffset{7});
                builder.emplace_instruction<BareReturnInstruction>(
                    entry, TaggedValueRef(call));
                ControlFlowGraph *graph = builder.finalize();
                ASSERT_TRUE(optimize_core_ir(session, *graph));
                auto result =
                    compile_to_aarch64(session, *graph, thread->code_cache(),
                                       aarch64_jit_side_exit_target(), {});
                ASSERT_TRUE(result);
                PublishedCode code = std::move(result).value();
                caller = thread->make_internal_raw<JitCodeObject>(
                    &vm, nullptr, code.code(),
                    select_aarch64_interpreter_tail_jit_entry_thunk(2),
                    code.constant_pool(), code.tagged_value_count(),
                    code.encoded_code_size(), code.frame_layout(),
                    code.take_reference_maps());
            }
            // Only the caller owns this version. Install another version
            // of the same source as the function's current entry.
            ASSERT_TRUE(fixture.jit_compile(L"loop"));
            ASSERT_NE(target, fixture.code_object(L"loop")->jit_call_entry);
            collect();
            ASSERT_EQ(version.value(), vm.lookup_jit_code_object(target));
            ASSERT_EQ(version.value(), vm.lookup_reference_map(poll).owner);
            std::array<uint64_t, MaxRegisterEntryParameters> args{};
            args[0] = Value::from_smi(2).as.integer;
            args[1] = Value::from_smi(42).as.integer;
            EXPECT_EQ(args[1], cl_test_enter_jit(
                                   Value::not_present(), args.data(), nullptr,
                                   caller->entry().bits(), nullptr, thread));
        }
        collect();
        EXPECT_EQ(nullptr, vm.lookup_jit_code_object(target));
        EXPECT_EQ(ReferenceMapLookup{}, vm.lookup_reference_map(poll));
        const CodeObject *source = fixture.code_object(L"loop");
        ASSERT_NE(nullptr, source->get_jit_code());
        EXPECT_EQ(source->get_jit_code(),
                  vm.lookup_jit_code_object(source->jit_call_entry));
    }

    TEST(AArch64Execution, RecursiveEntryPollRepairsLiveRoots)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def make(captured):
    def recurse(p, q, r, a, b, c, d, e, f, g): return captured
    return recurse
recurse = make(42)
def run(a, b, c, d, e, f, g):
    return recurse(True, True, True, a, b, c, d, e, f, g)
)");
        ThreadState *thread = fixture.thread();
        VirtualMachine &vm = *thread->get_machine();
        CodeObject *code = fixture.code_object(L"recurse");
        ASSERT_EQ(1u, code->n_freevars);
        // Use the closure entry ABI directly. Translating CopyFreeVars would
        // side-exit before reaching the recursive call.
        CompilationSession session{*thread};
        auto builder = GraphBuilder::core(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        Block *entry = builder.emplace_block();
        Block *recur = builder.emplace_block();
        Block *done = builder.emplace_block();
        auto param = [&](Block *block) {
            return builder.emplace_parameter<ParameterInstruction>(block);
        };
        auto condition = param(entry);
        std::vector<ProgramValueRef> inputs;
        for(uint32_t i = 1; i < code->function_signature.n_parameters; ++i)
            inputs.emplace_back(param(entry));
        builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_parameter<ParameterPointerInstruction>(entry);
        inputs.emplace_back(param(entry));
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition),
            builder.make_block_edge(entry, recur, inputs),
            builder.make_block_edge(entry, done, std::array{inputs[2]}));
        builder.emplace_instruction<BareReturnInstruction>(
            done, TaggedValueRef(param(done)));
        TaggedValueRef q(param(recur)), r(param(recur)), a(param(recur));
        TaggedValueRef b(param(recur)), c(param(recur)), d(param(recur));
        TaggedValueRef e(param(recur)), f(param(recur)), g(param(recur));
        TaggedValueRef self(param(recur));
        // Shift in False to stop after three calls. Rotate the objects
        // across x3..x7 and the two incoming stack slots.
        TaggedValueRef stop(builder.emplace_instruction<ConstInstruction>(
            recur, Value::False()));
        std::array next{q, r, stop, b, c, d, e, f, g, a};
        builder.emplace_instruction<IndirectManagedCallInstruction>(
            recur, self, self, next, BytecodePCOffset{7});
        builder.emplace_instruction<BareReturnInstruction>(recur, a);
        ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
            fixture, L"recurse", session, *builder.finalize()));
        const auto maps = code->get_jit_code()->reference_maps().entries();
        ASSERT_EQ(2u, maps.size());

        using Arguments = std::array<StackRoot<TValue<Float>>, 7>;
        Arguments objects{{{thread, thread->make_object_value<Float>(1.0)},
                           {thread, thread->make_object_value<Float>(2.0)},
                           {thread, thread->make_object_value<Float>(3.0)},
                           {thread, thread->make_object_value<Float>(4.0)},
                           {thread, thread->make_object_value<Float>(5.0)},
                           {thread, thread->make_object_value<Float>(6.0)},
                           {thread, thread->make_object_value<Float>(7.0)}}};
        StackRoot<TValue<Function>> function(thread,
                                             fixture.function(L"recurse"));
        struct Observation
        {
            ThreadState *thread;
            const Arguments &objects;
            Borrowed<TValue<Function>> function;
            std::span<const ReferenceMapEntry> maps;
            size_t entries = 0;
            std::array<int64_t, 7> previous{};
            int64_t previous_function = 0;

            void remember_addresses()
            {
                for(size_t i = 0; i < objects.size(); ++i)
                    previous[i] = objects[i].raw_value().as.integer;
                previous_function = function.raw_value().as.integer;
            }
        } state{thread, objects, function.borrow(), maps};
        state.remember_addresses();
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &) {
                auto &seen = *static_cast<Observation *>(opaque);
                const NativeStackWalk *walk = seen.thread->published_walk();
                ASSERT_NE(nullptr, walk);
                auto saved =
                    seen.thread->transition_execution_context().saved_gprs();
                size_t callers = 0;
                bool at_entry = false;
                walk->visit_frames([&](Value *fp, const char *pc, const Value *,
                                       const Value *) {
                    const auto address =
                        cl::detail::MachineAddressAccess::from_pointer(pc);
                    if(address == seen.maps[0].pc)
                    {
                        ASSERT_LT(seen.entries, 4u);
                        EXPECT_FALSE(at_entry);
                        at_entry = true;
                        const Value fn = seen.function.raw_value();
                        EXPECT_NE(seen.previous_function, fn.as.integer);
                        EXPECT_EQ(fn, std::bit_cast<Value>(saved[20]));
                        for(size_t i = 0; i < seen.objects.size(); ++i)
                        {
                            const size_t index =
                                (seen.entries + i) % seen.objects.size();
                            Value expected = seen.objects[index].raw_value();
                            EXPECT_NE(seen.previous[index],
                                      expected.as.integer);
                            EXPECT_EQ(expected,
                                      i < 5 ? std::bit_cast<Value>(saved[3 + i])
                                            : fp[FrameAboveFpSlots + (i - 5)]);
                        }
                    }
                    if(address != seen.maps[1].pc)
                        return;
                    ASSERT_TRUE(at_entry);
                    ASSERT_LT(callers, seen.entries);
                    // Each caller returns its own a, starting with the
                    // innermost suspended activation.
                    ++callers;
                    Value held =
                        seen.objects[seen.entries - callers].raw_value();
                    bool repaired = false;
                    visit_reference_map_root_slots(
                        decode_reference_map(seen.maps[1].map), fp, saved,
                        [&](HeapReferenceSlot slot) {
                            repaired |= slot.load_pointer() == held.as.ptr;
                        });
                    EXPECT_TRUE(repaired);
                });
                if(at_entry)
                {
                    EXPECT_EQ(seen.entries, callers);
                    ++seen.entries;
                }
                seen.remember_addresses();
            },
            &state);
        vm.start_forcing_safepoints(SafepointAction::ExplicitFullCollection);
        Value result =
            fixture.call(L"run", objects[0].raw_value(), objects[1].raw_value(),
                         objects[2].raw_value(), objects[3].raw_value(),
                         objects[4].raw_value(), objects[5].raw_value(),
                         objects[6].raw_value());
        vm.stop_forcing_safepoints();
        vm.clear_safepoint_request();
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_EQ(4u, state.entries);
        EXPECT_EQ(objects[0].raw_value(), result);
    }

    TEST(AArch64Execution, ManagedCallsRepairSuspendedCallerAcrossMixedFrames)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def caller(fn, held): pass
def loop(n):
    while n:
        n -= 1
    return n
def callback(n): return loop(n)
loop(2)
)");
        ASSERT_TRUE(fixture.jit_compile(L"loop"));
        ThreadState *thread = fixture.thread();
        VirtualMachine &vm = *thread->get_machine();
        JitCodeObject *loop = fixture.code_object(L"loop")->get_jit_code();
        CompilationSession session{*thread};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef fn(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef held(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef one(builder.emplace_instruction<ConstInstruction>(
            entry, Value::from_smi(1)));
        // First reach the compiled loop via an interpreted callback, then
        // call it directly. Neither callee receives the caller's live value.
        builder.emplace_instruction<IndirectManagedCallInstruction>(
            entry, fn, fn, std::array{one}, BytecodePCOffset{7});
        builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, fn, std::array{one}, loop, BytecodePCOffset{13});
        builder.emplace_instruction<BareReturnInstruction>(entry, held);
        ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
            fixture, L"caller", session, *builder.finalize()));
        const auto maps = fixture.code_object(L"caller")
                              ->get_jit_code()
                              ->reference_maps()
                              .entries();
        ASSERT_EQ(3u, maps.size());
        ASSERT_EQ(1u, loop->reference_maps().entries().size());
        StackRoot<TValue<Float>> expected(
            thread, thread->make_object_value<Float>(42.0));
        struct Observation
        {
            ThreadState *thread;
            Borrowed<TValue<Float>> expected;
            int64_t previous;
            MachineAddress loop;
            std::span<const ReferenceMapEntry> calls;
            std::array<unsigned, 2> polls{};
        } state{thread, expected.borrow(),
                expected.value().raw_value().as.integer,
                loop->reference_maps().entries().front().pc, maps.subspan(1)};
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &) {
                auto &seen = *static_cast<Observation *>(opaque);
                const Value current = seen.expected.raw_value();
                const NativeStackWalk *walk = seen.thread->published_walk();
                ASSERT_NE(nullptr, walk);
                bool in_loop = false;
                bool crossed_interpreter = false;
                walk->visit_frames([&](Value *fp, const char *pc, const Value *,
                                       const Value *) {
                    const auto address =
                        cl::detail::MachineAddressAccess::from_pointer(pc);
                    if(address == seen.loop)
                        in_loop = true;
                    if(!in_loop)
                        return;
                    if(classify_frame(pc) == StaticFrameKind::Interpreter)
                        crossed_interpreter = true;
                    for(size_t i = 0; i < seen.calls.size(); ++i)
                    {
                        if(address != seen.calls[i].pc)
                            continue;
                        // Only the indirect call passes through callback.
                        EXPECT_EQ(i == 0, crossed_interpreter);
                        ++seen.polls[i];
                        EXPECT_NE(seen.previous, current.as.integer);
                        const auto map =
                            decode_reference_map(seen.calls[i].map);
                        EXPECT_EQ(0u, map.register_mask);
                        // The loop count can also survive the first call.
                        bool repaired = false;
                        visit_reference_map_root_slots(
                            map, fp,
                            seen.thread->transition_execution_context()
                                .saved_gprs(),
                            [&](HeapReferenceSlot slot) {
                                repaired |=
                                    slot.load_pointer() == current.as.ptr;
                            });
                        EXPECT_TRUE(repaired);
                    }
                });
                seen.previous = current.as.integer;
            },
            &state);
        vm.start_forcing_safepoints(SafepointAction::ExplicitFullCollection);
        Value result =
            fixture.call(L"caller", fixture.function(L"callback").raw_value(),
                         expected.value().raw_value());
        vm.stop_forcing_safepoints();
        vm.clear_safepoint_request();
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_EQ(expected.value().raw_value(), result);
        EXPECT_EQ(1u, state.polls[0]);
        EXPECT_EQ(1u, state.polls[1]);
    }

    TEST(AArch64Execution, SuspendedCallerKeepsReplacedVersionAlive)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def caller(fn, held): return 17
def callback(): pass
def collect(): pass
)");
        ThreadState *thread = fixture.thread();
        VirtualMachine &vm = *thread->get_machine();
        CodeObject *source = fixture.code_object(L"caller");

        // B implements the bytecode. A calls back and returns a live spill.
        auto compilation = compile_jit_code(*thread, *source);
        ASSERT_TRUE(compilation);
        StackHeapRoot<JitCodeObject> replacement(thread, compilation.value());
        {
            CompilationSession session{*thread};
            auto builder = GraphBuilder::core(session);
            Block *entry = builder.emplace_block();
            TaggedValueRef fn(
                builder.emplace_parameter<ParameterInstruction>(entry));
            TaggedValueRef held(
                builder.emplace_parameter<ParameterInstruction>(entry));
            builder.emplace_instruction<IndirectManagedCallInstruction>(
                entry, fn, fn, std::span<const TaggedValueRef>{},
                BytecodePCOffset{7});
            builder.emplace_instruction<BareReturnInstruction>(entry, held);
            ASSERT_NO_FATAL_FAILURE(publish_managed_caller(
                fixture, L"caller", session, *builder.finalize()));
        }

        // Keep only borrowed identities for A. The source drops its last
        // strong reference while A is suspended in callback.
        JitCodeObject *original = source->get_jit_code();
        const MachineAddress entry = original->entry();
        const auto maps = original->reference_maps().entries();
        ASSERT_EQ(2u, maps.size());
        const ReferenceMapEntry call = maps.back();
        const MachineAddress next = replacement->entry();
        ASSERT_NE(entry, next);
        StackRoot<TValue<Float>> held(thread,
                                      thread->make_object_value<Float>(42.0));
        struct Observation
        {
            ThreadState *thread;
            CodeObject *source;
            CodeObject *callback;
            JitCodeObject *original;
            StackHeapRoot<JitCodeObject> &replacement;
            ReferenceMapEntry call;
            Borrowed<TValue<Float>> held;
            int64_t before = 0;
            unsigned observed = 0;
        } state{thread,       source,      fixture.code_object(L"callback"),
                original,     replacement, call,
                held.borrow()};

        vm.set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *thread, Value, Value *,
               CodeObject *code, uint32_t, const PublishedFrameState &) {
                auto &seen = *static_cast<Observation *>(opaque);
                if(code != seen.callback || !seen.replacement.get())
                    return;
                VirtualMachine &vm = *thread->get_machine();
                vm.stop_forcing_safepoints();
                ASSERT_EQ(seen.original, seen.source->get_jit_code());
                seen.before = seen.held.raw_value().as.integer;
                // Test-only replacement. Production publication is one-shot.
                // No safepoint may intervene between clearing and installing.
                seen.source->jit_code = nullptr;
                seen.source->publish_jit_code(seen.replacement.get());
                seen.replacement = nullptr;
                vm.request_collection(CollectionKind::Full);
            },
            &state);
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &marks) {
                auto &seen = *static_cast<Observation *>(opaque);
                if(seen.replacement.get())
                    return;
                VirtualMachine &vm = *seen.thread->get_machine();
                EXPECT_TRUE(marks.is_marked(seen.original));
                EXPECT_TRUE(marks.is_marked(seen.source->get_jit_code()));
                EXPECT_NE(seen.before, seen.held.raw_value().as.integer);
                const NativeStackWalk *walk = seen.thread->published_walk();
                ASSERT_NE(nullptr, walk);
                walk->visit_frames(
                    [&](Value *, const char *pc, const Value *, const Value *) {
                        if(cl::detail::MachineAddressAccess::from_pointer(pc) !=
                           seen.call.pc)
                            return;
                        ++seen.observed;
                        EXPECT_EQ(
                            (ReferenceMapLookup{seen.call.map, seen.original}),
                            vm.lookup_reference_map(seen.call.pc));
                    });
            },
            &state);
        vm.start_forcing_safepoints(SafepointAction::TestPoll);
        Value result =
            fixture.call(L"caller", fixture.function(L"callback").raw_value(),
                         held.value().raw_value());
        vm.stop_forcing_safepoints();
        vm.clear_safepoint_request();
        vm.set_safepoint_callback_for_testing(nullptr, nullptr);
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        ASSERT_EQ(1u, state.observed);
        EXPECT_EQ(held.value().raw_value(), result);
        EXPECT_EQ(next, source->jit_call_entry);

        vm.request_collection(CollectionKind::Full);
        EXPECT_EQ(Value::None(), fixture.call(L"collect"));
        EXPECT_EQ(nullptr, vm.lookup_jit_code_object(entry));
        EXPECT_EQ(ReferenceMapLookup{}, vm.lookup_reference_map(call.pc));
        ASSERT_NE(nullptr, vm.lookup_jit_code_object(next));
        EXPECT_EQ(source->get_jit_code(), vm.lookup_jit_code_object(next));
        EXPECT_EQ(Value::from_smi(17),
                  fixture.call(L"caller", Value::None(), Value::None()));
    }

    TEST(AArch64Execution, ManagedCallRegisterBoundariesAndEmission)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        for(auto kind: {InstructionKind::DirectManagedCallWithRefMap,
                        InstructionKind::IndirectManagedCallWithRefMap})
            for(size_t arity: {0u, 8u, 9u})
            {
                SCOPED_TRACE(static_cast<unsigned>(kind));
                SCOPED_TRACE(arity);
                CompilationSession session{test::compiler_thread()};
                auto builder = GraphBuilder::core(session);
                Block *entry = builder.emplace_block();
                TaggedValueRef input(
                    builder.emplace_parameter<ParameterInstruction>(entry));
                std::vector<TaggedValueRef> args(arity, input);
                const bool is_indirect =
                    kind == InstructionKind::IndirectManagedCallWithRefMap;
                const Instruction call = [&]() -> Instruction {
                    if(is_indirect)
                    {
                        TaggedValueRef function(
                            builder.emplace_parameter<ParameterInstruction>(
                                entry));
                        return builder.emplace_instruction<
                            IndirectManagedCallInstruction>(
                            entry, function, function, args,
                            BytecodePCOffset{7});
                    }
                    return builder
                        .emplace_instruction<DirectManagedCallInstruction>(
                            entry, input, args, target.get(),
                            BytecodePCOffset{7});
                }();
                builder.emplace_instruction<BareReturnInstruction>(
                    entry, TaggedValueRef(call));
                auto *graph = builder.finalize();
                ASSERT_TRUE(optimize_core_ir(session, *graph));
                auto allocation =
                    lower_to_aarch64_machine_ir(session, *graph, {});
                ASSERT_TRUE(allocation);
                const auto &output = allocation.value();
                EXPECT_EQ(arity == 9 ? 1u : 0u,
                          output.assignments.frame_layout().outgoing_slots());
                const auto &machine = *output.graph;
                const auto instructions =
                    machine.normal_entry_block()->instructions();
                auto found =
                    std::ranges::find(instructions, kind, &Instruction::kind);
                ASSERT_NE(instructions.end(), found);
                const Instruction mapped = *found;
                const uint32_t first = is_indirect ? 1 : 0;
                ASSERT_EQ(first + arity, mapped.operand_count());
                if(is_indirect)
                    EXPECT_EQ(ResolvedLocation::reg({RegisterClass::GPR, 20}),
                              output.assignments.input(mapped, 0));
                for(uint32_t i = 0; i < arity && i < 8; ++i)
                    EXPECT_EQ(ResolvedLocation::reg({RegisterClass::GPR,
                                                     static_cast<uint8_t>(i)}),
                              output.assignments.input(mapped, first + i));
                if(arity == 9)
                    EXPECT_EQ(ResolvedLocation::stack(StackOffset(-16)),
                              output.assignments.input(mapped, first + 8));
                EXPECT_EQ(ResolvedLocation::reg(x0),
                          output.assignments.result(mapped.id()));
                // The argument copies die Early and the result begins Late.
                EXPECT_TRUE(
                    machine.reference_map(mapped.reference_map_id()).empty());

                ThreadState &thread = test::compiler_thread();
                VirtualMachine &vm = *thread.get_machine();
                auto stubs = vm.aarch64_stubs(thread);
                ASSERT_TRUE(stubs);
                auto emission = emit_aarch64_from_cfg(
                    machine, output.assignments, thread.code_cache(),
                    {no_side_exit_thunk(), (*stubs)->entries(),
                     cl::detail::MachineAddressAccess::from_pointer(
                         vm.safepoint_requests().pending_address())});
                ASSERT_TRUE(emission);
                const PublishedCode &code = emission.value();
                auto maps = code.reference_maps().entries();
                ASSERT_EQ(2u, maps.size());
                EXPECT_EQ(0u,
                          decode_reference_map(maps.back().map).register_mask);
                // The map PC follows the call and starts the ordinary return
                // epilogue immediately, with no adapter-specific cleanup.
                const MachineAddress resume = maps.back().pc;
                const auto *call_pc =
                    reinterpret_cast<const uint8_t *>(resume.bits()) -
                    sizeof(uint32_t);
                const uint32_t branch = instruction_at(call_pc, 0);
                const int64_t displacement =
                    resume.displacement_to(target->entry()) + 4;
                if(is_indirect ||
                   !aarch64_detail::fits_signed_scaled_displacement(
                       displacement, 26, 2))
                    EXPECT_EQ(0xd63f0200u, branch);  // blr x16
                else
                    EXPECT_EQ(0x94000000u, branch & 0xfc000000u);  // bl
                EXPECT_EQ(0x910003bfu,
                          instruction_at(call_pc, 1));  // mov sp, x29
                ASSERT_EQ(is_indirect ? 0u : 1u, code.tagged_values().size());
                if(!is_indirect)
                    EXPECT_EQ(target.get(),
                              code.tagged_values().front().as.ptr);
            }
    }

    TEST(AArch64Execution, IndirectManagedCallRootsFunctionUntilLastUse)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef function(
            builder.emplace_parameter<ParameterInstruction>(entry));
        auto first =
            builder.emplace_instruction<IndirectManagedCallInstruction>(
                entry, function, function, std::span<const TaggedValueRef>{},
                BytecodePCOffset{7});
        auto second =
            builder.emplace_instruction<IndirectManagedCallInstruction>(
                entry, function, function, std::array{TaggedValueRef(first)},
                BytecodePCOffset{13});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(second));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        size_t count = 0;
        for(Instruction instruction:
            machine.normal_entry_block()->instructions())
        {
            if(instruction.kind() !=
               InstructionKind::IndirectManagedCallWithRefMap)
                continue;
            auto call =
                instruction.as<IndirectManagedCallWithRefMapInstruction>();
            EXPECT_EQ(
                ResolvedLocation::reg({RegisterClass::GPR, 20}),
                output.assignments.input(call, call.function_operand_index));
            const auto roots = machine.reference_map(call.reference_map_id());
            if(count == 0)
            {
                ASSERT_EQ(1u, roots.size());
                EXPECT_TRUE(roots.front().is_stack());
            }
            else
                EXPECT_TRUE(roots.empty());
            ++count;
        }
        EXPECT_EQ(2u, count);
    }

    TEST(AArch64Execution, IndirectManagedCallsKeepDistinctFunctions)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        std::span<const TaggedValueRef> args;
        builder.emplace_instruction<IndirectManagedCallInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(a), args,
            BytecodePCOffset{7});
        auto result =
            builder.emplace_instruction<IndirectManagedCallInstruction>(
                entry, TaggedValueRef(b), TaggedValueRef(b), args,
                BytecodePCOffset{13});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        std::vector<IndirectManagedCallWithRefMapInstruction> calls;
        for(Instruction instruction:
            machine.normal_entry_block()->instructions())
        {
            if(instruction.kind() ==
               InstructionKind::IndirectManagedCallWithRefMap)
                calls.push_back(
                    instruction.as<IndirectManagedCallWithRefMapInstruction>());
        }
        ASSERT_EQ(2u, calls.size());
        for(auto call: calls)
        {
            EXPECT_EQ(
                ResolvedLocation::reg({RegisterClass::GPR, 20}),
                output.assignments.input(call, call.function_operand_index));
        }
        EXPECT_EQ(a.id(), calls[0].function().instruction_id());
        EXPECT_EQ(b.id(), calls[1].function().instruction_id());
        EXPECT_NE(calls[0].reference_map_id(), calls[1].reference_map_id());
        // Only the second function survives the first call.
        const auto roots = machine.reference_map(calls[0].reference_map_id());
        ASSERT_EQ(1u, roots.size());
        ASSERT_TRUE(roots.front().is_stack());
        EXPECT_EQ(StackOffset(-8), roots.front().stack());
        EXPECT_TRUE(machine.reference_map(calls[1].reference_map_id()).empty());
    }

    TEST(AArch64Execution, IncomingStackParameterSurvivesPollAndManagedCall)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        // The ninth argument at FP + 16 is dead. Only the tenth stays live.
        for(size_t i = 0; i < 9; ++i)
            builder.emplace_parameter<ParameterInstruction>(entry);
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<PollInstruction>(entry);
        builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, TaggedValueRef(value), std::span<const TaggedValueRef>{},
            target.get(), BytecodePCOffset{7});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        const StackOffset incoming(24);
        ASSERT_EQ(2u, machine.reference_map_count());
        const auto instructions = machine.normal_entry_block()->instructions();
        for(auto kind: {InstructionKind::PollWithRefMap,
                        InstructionKind::DirectManagedCallWithRefMap})
        {
            auto stop =
                std::ranges::find(instructions, kind, &Instruction::kind);
            ASSERT_NE(instructions.end(), stop);
            const auto roots =
                machine.reference_map((*stop).reference_map_id());
            ASSERT_EQ(1u, roots.size());
            EXPECT_EQ(ResolvedLocation::stack(incoming), roots.front());
        }
        auto call = std::ranges::find(
            instructions, InstructionKind::DirectManagedCallWithRefMap,
            &Instruction::kind);
        auto load = std::ranges::find(call, instructions.end(),
                                      InstructionKind::RegisterLoadStack,
                                      &Instruction::kind);
        ASSERT_NE(instructions.end(), load);
        auto reload = (*load).as<RegisterLoadStackInstruction>();
        EXPECT_EQ(StackOffset(24), reload.source());
        EXPECT_EQ(x0, reload.destination());
    }

    TEST(AArch64Execution, ManagedCallReloadsTheMappedSpill)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef value(
            builder.emplace_parameter<ParameterInstruction>(entry));
        std::array args{value};
        builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, value, args, target.get(), BytecodePCOffset{7});
        builder.emplace_instruction<BareReturnInstruction>(entry, value);
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &machine = *allocation.value().graph;
        const auto instructions = machine.normal_entry_block()->instructions();
        auto call = std::ranges::find(
            instructions, InstructionKind::DirectManagedCallWithRefMap,
            &Instruction::kind);
        ASSERT_NE(instructions.end(), call);
        const auto roots = machine.reference_map((*call).reference_map_id());
        ASSERT_EQ(1u, roots.size());
        ASSERT_TRUE(roots.front().is_stack());
        const StackOffset spill = roots.front().stack();
        EXPECT_EQ(StackOffset(-8), spill);
        auto store = std::ranges::find(instructions.begin(), call,
                                       InstructionKind::RegisterStoreStack,
                                       &Instruction::kind);
        ASSERT_NE(call, store);
        auto save = (*store).as<RegisterStoreStackInstruction>();
        EXPECT_EQ(x0, save.source());
        EXPECT_EQ(spill, save.destination());
        auto load = std::ranges::find(call, instructions.end(),
                                      InstructionKind::RegisterLoadStack,
                                      &Instruction::kind);
        ASSERT_NE(instructions.end(), load);
        auto reload = (*load).as<RegisterLoadStackInstruction>();
        EXPECT_EQ(spill, reload.source());
        EXPECT_EQ(x0, reload.destination());
    }

    TEST(AArch64Execution, ManagedCallKeepsRecoveryOnlyRoot)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto call = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, TaggedValueRef(value), std::span<const TaggedValueRef>{},
            target.get(), BytecodePCOffset{7});
        std::array captured{ProgramValueRef(value)};
        auto snapshot = builder.emplace_instruction<SnapshotInstruction>(
            entry, captured, BytecodePCOffset{13});
        auto guard = builder.emplace_instruction<InlineTagGuardInstruction>(
            entry, TaggedValueRef(call), SnapshotRef(snapshot),
            TaggedValueClass::smi());
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(guard));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        const auto instructions = machine.normal_entry_block()->instructions();
        auto mapped = std::ranges::find(
            instructions, InstructionKind::DirectManagedCallWithRefMap,
            &Instruction::kind);
        ASSERT_NE(instructions.end(), mapped);
        const auto roots = machine.reference_map((*mapped).reference_map_id());
        ASSERT_EQ(1u, roots.size());
        ASSERT_TRUE(roots.front().is_stack());
        auto found = std::ranges::find(
            instructions, InstructionKind::InlineTagGuardWithSideExit,
            &Instruction::kind);
        ASSERT_NE(instructions.end(), found);
        auto lowered = (*found).as<InlineTagGuardWithSideExitInstruction>();
        ASSERT_EQ(1u, lowered.side_exit_arguments().size());
        EXPECT_EQ(value.id(),
                  lowered.side_exit_arguments()[0].instruction_id());
        EXPECT_EQ(roots.front(),
                  output.assignments.input(
                      lowered, lowered.side_exit_arguments_operand_index));
    }

    TEST(AArch64Execution, ManagedCallsShareTheLargestOutgoingReservation)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef input(
            builder.emplace_parameter<ParameterInstruction>(entry));
        auto first = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, input, std::vector<TaggedValueRef>(9, input), target.get(),
            BytecodePCOffset{7});
        TaggedValueRef result(first);
        auto second =
            builder.emplace_instruction<IndirectManagedCallInstruction>(
                entry, result, result, std::vector<TaggedValueRef>(11, result),
                BytecodePCOffset{13});
        auto last = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, result,
            std::vector<TaggedValueRef>(10, TaggedValueRef(second)),
            target.get(), BytecodePCOffset{19});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(last));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        // Neither the function nor the alignment padding is an outgoing slot.
        EXPECT_EQ(3u, output.assignments.frame_layout().outgoing_slots());
        const auto &machine = *output.graph;
        constexpr std::array<uint32_t, 3> overflow = {1, 3, 2};
        size_t index = 0;
        for(Instruction call: machine.normal_entry_block()->instructions())
        {
            if(!call.has_reference_map() ||
               call.kind() == InstructionKind::PollWithRefMap)
                continue;
            ASSERT_LT(index, overflow.size());
            const bool is_indirect = index == 1;
            ASSERT_EQ(is_indirect
                          ? InstructionKind::IndirectManagedCallWithRefMap
                          : InstructionKind::DirectManagedCallWithRefMap,
                      call.kind());
            const uint32_t first_stack_operand = is_indirect ? 9 : 8;
            ASSERT_EQ(first_stack_operand + overflow[index],
                      call.operand_count());
            for(uint32_t slot = 0; slot < overflow[index]; ++slot)
                EXPECT_EQ(
                    ResolvedLocation::stack(
                        StackOffset(-32 + static_cast<int32_t>(8 * slot))),
                    output.assignments.input(call, first_stack_operand + slot));
            EXPECT_TRUE(machine.reference_map(call.reference_map_id()).empty());
            ++index;
        }
        EXPECT_EQ(overflow.size(), index);
    }

    namespace
    {
        constexpr StackLocation
            first_outgoing(StackLocationKind::OutgoingCallArgument, 0);

        // Define the register arguments after the poll so the ninth argument
        // is the only live value at the poll.
        void append_polled_call(GraphBuilder &builder, Block *block,
                                JitCodeObject *target, TaggedValueRef ninth)
        {
            builder.emplace_instruction<PollWithRefMapInstruction>(
                block, builder.emplace_reference_map());
            TaggedValueRef fill(builder.emplace_instruction<ConstInstruction>(
                block, Value::None()));
            std::vector<TaggedValueRef> args(8, fill);
            args.push_back(ninth);
            auto call = builder.emplace_instruction<
                DirectManagedCallWithRefMapInstruction>(
                block, args, target, BytecodePCOffset{17},
                builder.emplace_reference_map());
            builder.emplace_instruction<BareReturnInstruction>(
                block, TaggedValueRef(call));
        }

        void expect_staged_argument(const RegisterAllocatedCFG &output,
                                    const Block &block)
        {
            const auto instructions = block.instructions();
            auto poll =
                std::ranges::find(instructions, InstructionKind::PollWithRefMap,
                                  &Instruction::kind);
            ASSERT_NE(instructions.end(), poll);
            auto mapped =
                std::ranges::find(poll, instructions.end(),
                                  InstructionKind::DirectManagedCallWithRefMap,
                                  &Instruction::kind);
            ASSERT_NE(instructions.end(), mapped);
            // A store here could overwrite the value repaired by the collector.
            for(auto it = poll; it != mapped; ++it)
                if((*it).kind() == InstructionKind::RegisterStoreStack)
                    EXPECT_NE(output.assignments.frame_layout().project(
                                  first_outgoing),
                              (*it)
                                  .as<RegisterStoreStackInstruction>()
                                  .destination());
            const Instruction call = *mapped;
            const auto roots =
                output.graph->reference_map((*poll).reference_map_id());
            ASSERT_EQ(1u, roots.size());
            EXPECT_EQ(
                ResolvedLocation::stack(
                    output.assignments.frame_layout().project(first_outgoing)),
                roots.front());
            EXPECT_EQ(roots.front(), output.assignments.input(call, 8));
            EXPECT_TRUE(
                output.graph->reference_map(call.reference_map_id()).empty());
        }
    }  // namespace

    TEST(AArch64Execution, ManagedCallsAndNativeCallsPrintTheirMachineRoots)
    {
        StackHeapRoot<JitCodeObject> plain_target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        std::vector<TaggedValueRef> args;
        for(size_t i = 0; i < 8; ++i)
            args.emplace_back(
                builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef incoming(
            builder.emplace_parameter<ParameterInstruction>(entry));
        const TaggedValueRef function = args[1];
        args.push_back(args.front());
        builder.emplace_instruction<PollInstruction>(entry);
        auto plain = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, function, args, plain_target.get(), BytecodePCOffset{7});
        builder.emplace_instruction<PollInstruction>(entry);
        auto native = builder.emplace_instruction<NativeCallInstruction>(
            entry, std::array{TaggedValueRef(plain)},
            NativeCallTarget{erase_trusted_handler_target(
                                 +[](ThreadState *, Value v) { return v; }),
                             ReentrantEffects});
        auto helper = builder.emplace_instruction<NativeCallInstruction>(
            entry, std::array{TaggedValueRef(native), incoming},
            NativeCallTarget{
                erase_trusted_handler_target(test_trusted_binary_handler),
                TrustedHandlerEffects::None});
        auto indirect =
            builder.emplace_instruction<IndirectManagedCallInstruction>(
                entry, function, function,
                std::array{TaggedValueRef(helper), incoming},
                BytecodePCOffset{23});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(indirect));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        const std::string dump = format_ir(machine, output.assignments);
        SCOPED_TRACE(dump);
        ASSERT_EQ(5u, machine.reference_map_count());
        EXPECT_EQ(1u, output.assignments.frame_layout().incoming_slots());
        EXPECT_EQ(1u, output.assignments.frame_layout().spill_slots());
        EXPECT_EQ(1u, output.assignments.frame_layout().outgoing_slots());
        EXPECT_EQ(4u, output.assignments.frame_layout().frame_size_in_slots());
        // Check each stop in program order, leaving intervening copies free
        // to use any legal register.
        size_t next = 0;
        for(const char *fragment:
            {"poll_with_ref_map {reference_map_id = rm0 [x0, x1, x2, x3, "
             "x4, x5, x6, x7, [fp + 16]]}",
             "direct_managed_call_with_ref_map [",
             "%0@[fp - 32]] {compiled_target = jit0, "
             "interpreter_return_pc_offset = 7, reference_map_id = rm1 "
             "[[fp - 8], [fp + 16]]}",
             "poll_with_ref_map {reference_map_id = rm2 [[fp - 8], "
             "[fp + 16], x0]}",
             "native_call_with_ref_map [%9@x1] {target = <trusted_handler>, "
             "effects = "
             "Allocate|MutateExistingObjects|CallPython|MayEnterSafepoint, "
             "reference_map_id = rm3 [[fp - 8], [fp + 16]]}",
             "no_safepoint_call [%10@x1, %8@x2] {target = <trusted_handler>}",
             "indirect_managed_call_with_ref_map %1@x20, [%11@x0, %8@x1] "
             "{interpreter_return_pc_offset = 23, "
             "reference_map_id = rm4 []}"})
        {
            next = dump.find(fragment, next);
            ASSERT_NE(std::string::npos, next) << fragment;
            next += std::strlen(fragment);
        }
    }

    TEST(AArch64Execution, ManagedCallArgumentStagedBeforePoll)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto checked = builder.emplace_parameter<ParameterInstruction>(entry);
        auto parameter = builder.make_instruction<ParameterInstruction>();
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            std::array{ProgramValueRef(parameter)}, BytecodePCOffset{7});
        auto region = builder.make_side_exit_region(std::array{parameter.id()},
                                                    std::array{exit.id()});
        auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(checked),
                std::array{ProgramValueRef(value)}, TaggedValueClass::smi(),
                region->id());
        append_polled_call(builder, entry, target.get(), TaggedValueRef(value));
        auto *graph = builder.finalize();
        auto platform = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(platform);
        auto overrides = platform.value().instruction_overrides();
        // Narrow the guard's AnyLocation recovery use to force staging
        // before the poll, independently of the allocator's split heuristic.
        auto found = std::ranges::find(
            overrides, guard.id(),
            &InstructionAllocationConstraints::instruction_id);
        ASSERT_NE(overrides.end(), found);
        *found = InstructionAllocationConstraints(
            guard,
            {{guard.side_exit_arguments_operand_index, AccessTiming::Late,
              LocationRequirement::fixed(
                  PhysicalLocation::stack(first_outgoing))}});
        AllocationConstraints constraints(
            platform.value().target(), std::move(overrides),
            platform.value().incoming_parameter_slots(),
            platform.value().outgoing_argument_slots());
        auto allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        EXPECT_EQ(1u, output.assignments.frame_layout().outgoing_slots());
        expect_staged_argument(output, *output.graph->normal_entry_block());
        const ResolvedLocation recovery = output.assignments.input(
            guard, guard.side_exit_arguments_operand_index);
        ASSERT_EQ(ResolvedLocation::stack(StackOffset(-16)), recovery);
        const SideExitBindings bindings =
            build_aarch64_side_exit_bindings(*output.graph, output.assignments);
        EXPECT_EQ(
            (SideExitBinding{region->id(), {TransitionLocation::stack(-2)}}),
            bindings[bindings.binding_for(guard.id())]);
        const std::string dump = format_ir(*output.graph, output.assignments);
        EXPECT_NE(std::string::npos,
                  dump.find("[%0@[fp - 16]] {expected_class = "
                            "smi, side_exit_region = sr0}"))
            << dump;
        const auto instructions =
            output.graph->normal_entry_block()->instructions();
        auto poll = std::ranges::find(
            instructions, InstructionKind::PollWithRefMap, &Instruction::kind);
        ASSERT_NE(instructions.end(), poll);
        auto store = std::ranges::find(instructions.begin(), poll,
                                       InstructionKind::RegisterStoreStack,
                                       &Instruction::kind);
        ASSERT_NE(poll, store);
        auto save = (*store).as<RegisterStoreStackInstruction>();
        EXPECT_EQ(x0, save.source());
        EXPECT_EQ(recovery.stack(), save.destination());
    }

    TEST(AArch64Execution, ManagedCallReuseExcludesStaleOutgoingRoots)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef input(
            builder.emplace_parameter<ParameterInstruction>(entry));
        builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, input, std::vector<TaggedValueRef>(11, input), target.get(),
            BytecodePCOffset{7});
        builder.emplace_instruction<PollInstruction>(entry);
        TaggedValueRef next(builder.emplace_instruction<ConstInstruction>(
            entry, Value::None()));
        auto call = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, next, std::vector<TaggedValueRef>(9, next), target.get(),
            BytecodePCOffset{13});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        EXPECT_EQ(3u, output.assignments.frame_layout().outgoing_slots());
        const auto &machine = *output.graph;
        ASSERT_EQ(4u, machine.reference_map_count());
        size_t stores = 0;
        bool saw_poll = false;
        for(Instruction instruction:
            machine.normal_entry_block()->instructions())
        {
            if(instruction.kind() == InstructionKind::RegisterStoreStack)
            {
                auto slot = instruction.as<RegisterStoreStackInstruction>()
                                .destination();
                if(output.assignments.frame_layout().unproject(slot).kind() ==
                   StackLocationKind::OutgoingCallArgument)
                    ++stores;
            }
            if(instruction.kind() == InstructionKind::PollWithRefMap)
            {
                if(instruction.reference_map_id() == ReferenceMapId(0))
                {
                    EXPECT_EQ(0u, stores);
                    continue;
                }
                EXPECT_EQ(3u, stores);
                saw_poll = true;
            }
            if(instruction.has_reference_map())
                EXPECT_TRUE(
                    machine.reference_map(instruction.reference_map_id())
                        .empty());
            if(instruction.kind() ==
               InstructionKind::DirectManagedCallWithRefMap)
                EXPECT_EQ(ResolvedLocation::stack(
                              output.assignments.frame_layout().project(
                                  first_outgoing)),
                          output.assignments.input(instruction, 8));
        }
        EXPECT_TRUE(saw_poll);
        EXPECT_EQ(4u, stores);
    }

    TEST(AArch64Execution, ManagedCallArgumentStagedOnIncomingEdge)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *body = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, body,
                                           std::array{ProgramValueRef(value)}));
        auto parameter = builder.emplace_parameter<ParameterInstruction>(body);
        append_polled_call(builder, body, target.get(),
                           TaggedValueRef(parameter));
        auto *graph = builder.finalize();
        auto platform = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(platform);
        auto overrides = platform.value().instruction_overrides();
        overrides.emplace_back(
            parameter, std::vector<ProgramValueUseConstraint>{},
            ResultConstraint{AccessTiming::Late,
                             LocationRequirement::fixed(
                                 PhysicalLocation::stack(first_outgoing))});
        AllocationConstraints constraints(
            platform.value().target(), std::move(overrides),
            platform.value().incoming_parameter_slots(),
            platform.value().outgoing_argument_slots());
        auto allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto edges =
            output.graph->normal_entry_block()->block_successor_edges();
        ASSERT_EQ(1u, edges.size());
        const Block *transfer = edges.front()->target();
        ASSERT_EQ(InstructionKind::RegisterStoreStack,
                  transfer->instruction_at(0).kind());
        auto store =
            transfer->instruction_at(0).as<RegisterStoreStackInstruction>();
        EXPECT_EQ(x0, store.source());
        EXPECT_EQ(output.assignments.frame_layout().project(first_outgoing),
                  store.destination());
        ASSERT_EQ(1u, transfer->block_successor_edges().size());
        const Block *successor =
            transfer->block_successor_edges().front()->target();
        expect_staged_argument(output, *successor);
        EXPECT_EQ(InstructionKind::PollWithRefMap,
                  successor->instruction_at(0).kind());
    }

    TEST(AArch64Execution, ManagedCallPreservesIncomingAndSpillRoots)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef reg(
            builder.emplace_parameter<ParameterInstruction>(entry));
        for(size_t i = 1; i < 8; ++i)
            builder.emplace_parameter<ParameterInstruction>(entry);
        TaggedValueRef incoming(
            builder.emplace_parameter<ParameterInstruction>(entry));
        builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, reg, std::vector<TaggedValueRef>(9, reg), target.get(),
            BytecodePCOffset{7});
        auto call = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, reg, std::array{reg, incoming}, target.get(),
            BytecodePCOffset{13});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        const auto instructions = machine.normal_entry_block()->instructions();
        auto first = std::ranges::find(
            instructions, InstructionKind::DirectManagedCallWithRefMap,
            &Instruction::kind);
        ASSERT_NE(instructions.end(), first);
        EXPECT_EQ(
            ResolvedLocation::stack(
                output.assignments.frame_layout().project(first_outgoing)),
            output.assignments.input(*first, 8));
        const auto roots = machine.reference_map((*first).reference_map_id());
        ASSERT_EQ(2u, roots.size());
        const auto parameter = ResolvedLocation::stack(StackOffset(16));
        EXPECT_NE(roots.end(), std::ranges::find(roots, parameter));
        std::optional<StackOffset> spill_load;
        std::optional<StackOffset> incoming_load;
        auto second = first;
        ++second;
        for(; second != instructions.end(); ++second)
        {
            if((*second).kind() == InstructionKind::DirectManagedCallWithRefMap)
                break;
            if((*second).kind() != InstructionKind::RegisterLoadStack)
                continue;
            auto load = (*second).as<RegisterLoadStackInstruction>();
            if(load.destination() == x0)
                spill_load = load.source();
            else if(load.destination() == x1)
                incoming_load = load.source();
        }
        ASSERT_NE(instructions.end(), second);
        ASSERT_TRUE(spill_load);
        ASSERT_TRUE(incoming_load);
        EXPECT_EQ(
            StackLocationKind::SpillSlot,
            output.assignments.frame_layout().unproject(*spill_load).kind());
        EXPECT_NE(roots.end(), std::ranges::find(roots, ResolvedLocation::stack(
                                                            *spill_load)));
        EXPECT_EQ(parameter, ResolvedLocation::stack(*incoming_load));
        EXPECT_TRUE(
            machine.reference_map((*second).reference_map_id()).empty());
    }

    TEST(AArch64Execution, SafepointingNativeCallArgumentRegisterLimit)
    {
        auto check = []<typename... Args>(
                         Value (*target)(ThreadState *, Args...)) {
            constexpr size_t arity = sizeof...(Args);
            SCOPED_TRACE(arity);
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::core(session);
            Block *entry = builder.emplace_block();
            auto input = builder.emplace_parameter<ParameterInstruction>(entry);
            std::vector<TaggedValueRef> args(arity, TaggedValueRef(input));
            auto call = builder.emplace_instruction<NativeCallInstruction>(
                entry, args,
                NativeCallTarget{reinterpret_cast<TrustedHandlerTarget>(target),
                                 ReentrantEffects});
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(call));
            auto *graph = builder.finalize();
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
            if constexpr(arity == 8)
            {
                ASSERT_FALSE(allocation);
                EXPECT_EQ(
                    RegisterAllocationError::UnsupportedNativeCallArity,
                    std::get<RegisterAllocationError>(allocation.error()));
                return;
            }

            ASSERT_TRUE(allocation);
            const auto &output = allocation.value();
            const auto &machine = *output.graph;
            ASSERT_EQ(2u, machine.reference_map_count());
            const Block *block = machine.normal_entry_block();
            const auto instructions = block->instructions();
            auto found = std::ranges::find(
                instructions, InstructionKind::NativeCallWithRefMap,
                &Instruction::kind);
            ASSERT_NE(instructions.end(), found);
            auto mapped = (*found).as<NativeCallWithRefMapInstruction>();
            ASSERT_EQ(arity, mapped.arguments().size());
            for(size_t i = 0; i < arity; ++i)
            {
                EXPECT_EQ(input.id(), mapped.arguments()[i].instruction_id());
                EXPECT_EQ(ResolvedLocation::reg(PhysicalRegister(
                              RegisterClass::GPR, static_cast<uint8_t>(i + 1))),
                          output.assignments.input(mapped, i));
            }
            EXPECT_EQ(ResolvedLocation::reg(x0),
                      output.assignments.result(mapped.id()));
            // All argument copies die Early and the result starts Late.
            EXPECT_TRUE(
                machine.reference_map(mapped.reference_map_id()).empty());
        };
        check(+[](ThreadState *) { return Value::None(); });
        check(+[](ThreadState *, Value a, Value, Value, Value, Value, Value,
                  Value) { return a; });
        check(+[](ThreadState *, Value a, Value, Value, Value, Value, Value,
                  Value, Value) { return a; });
    }

    TEST(AArch64Execution, SafepointingNativeCallOnlyReportsTaggedSpill)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto tagged = builder.emplace_parameter<ParameterInstruction>(entry);
        auto other = builder.emplace_parameter<ParameterInstruction>(entry);
        auto number = builder.emplace_instruction<UnboxF64Instruction>(
            entry, TaggedValueRef(other));
        std::array args{TaggedValueRef(tagged)};
        auto target = erase_trusted_handler_target(
            +[](ThreadState *, Value value) { return value; });
        builder.emplace_instruction<NativeCallInstruction>(
            entry, args, NativeCallTarget{target, ReentrantEffects});
        auto unboxed = builder.emplace_instruction<UnboxF64Instruction>(
            entry, TaggedValueRef(tagged));
        auto sum = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(number), F64Ref(unboxed));
        auto result =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(sum));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        auto *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &machine = *output.graph;
        ASSERT_EQ(2u, machine.reference_map_count());
        std::optional<StackOffset> tagged_slot;
        std::optional<StackOffset> double_slot;
        bool saw_call = false;
        for(Instruction instruction:
            machine.normal_entry_block()->instructions())
        {
            if(instruction.kind() == InstructionKind::RegisterStoreStack)
            {
                ASSERT_FALSE(saw_call);
                auto store = instruction.as<RegisterStoreStackInstruction>();
                const StackOffset destination = store.destination();
                EXPECT_EQ(StackLocationKind::SpillSlot,
                          output.assignments.frame_layout()
                              .unproject(destination)
                              .kind());
                auto &slot =
                    store.source().register_class() == RegisterClass::GPR
                        ? tagged_slot
                        : double_slot;
                ASSERT_FALSE(slot.has_value());
                slot = destination;
            }
            else if(instruction.kind() == InstructionKind::NativeCallWithRefMap)
            {
                ASSERT_TRUE(tagged_slot);
                ASSERT_TRUE(double_slot);
                EXPECT_NE(*tagged_slot, *double_slot);
                const auto roots =
                    machine.reference_map(instruction.reference_map_id());
                ASSERT_EQ(1u, roots.size());
                EXPECT_EQ(ResolvedLocation::stack(*tagged_slot), roots.front());
                saw_call = true;
            }
            else if(instruction.kind() == InstructionKind::RegisterLoadStack)
            {
                ASSERT_TRUE(saw_call);
                auto load = instruction.as<RegisterLoadStackInstruction>();
                const bool tagged_load =
                    load.destination().register_class() == RegisterClass::GPR;
                auto &slot = tagged_load ? tagged_slot : double_slot;
                ASSERT_TRUE(slot);
                EXPECT_EQ(*slot, load.source());
                EXPECT_EQ(ResolvedLocation::reg(load.destination()),
                          tagged_load ? output.assignments.input(unboxed, 0)
                                      : output.assignments.input(sum, 0));
                slot.reset();
            }
        }
        EXPECT_TRUE(saw_call);
        EXPECT_FALSE(tagged_slot);
        EXPECT_FALSE(double_slot);
    }

    TEST(AArch64Execution, NativeCallArgumentRegisterLimit)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());

        auto check = [&]<typename... Args>(
                         Value (*target)(ThreadState *, Args...)) {
            constexpr size_t arity = sizeof...(Args);
            SCOPED_TRACE(arity);
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::core(session);
            Block *entry = builder.emplace_block();
            std::vector<TaggedValueRef> arguments;
            for(size_t i = 0; i < arity; ++i)
                arguments.emplace_back(
                    builder.emplace_instruction<ConstInstruction>(
                        entry, Value::from_smi(static_cast<int64_t>(i + 1))));
            auto call = builder.emplace_instruction<NativeCallInstruction>(
                entry, arguments,
                NativeCallTarget{reinterpret_cast<TrustedHandlerTarget>(target),
                                 TrustedHandlerEffects::None});
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(call));
            ControlFlowGraph *graph = builder.finalize();

            CodeCache cache;
            auto compiled = compile_to_aarch64(session, *graph, cache,
                                               no_side_exit_thunk(), {});
            if constexpr(arity == 8)
            {
                ASSERT_FALSE(compiled);
                EXPECT_EQ(RegisterAllocationError::UnsupportedNativeCallArity,
                          std::get<RegisterAllocationError>(compiled.error()));
                return;
            }
            ASSERT_TRUE(compiled);
            expected_trusted_handler_thread = context.thread();
            const uint64_t result =
                execute_published_jit(compiled.value(), {}, context.thread());
            expected_trusted_handler_thread = nullptr;
            EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer), result);
        };
        check(+[](ThreadState *thread) {
            return thread == expected_trusted_handler_thread ? Value::True()
                                                             : Value::False();
        });
        check(+[](ThreadState *thread, Value a, Value b, Value c, Value d,
                  Value e, Value f, Value g) {
            const std::array values{a, b, c, d, e, f, g};
            for(size_t i = 0; i < values.size(); ++i)
                if(values[i] != Value::from_smi(static_cast<int64_t>(i + 1)))
                    return Value::False();
            return thread == expected_trusted_handler_thread ? Value::True()
                                                             : Value::False();
        });
        check(+[](ThreadState *, Value, Value, Value, Value, Value, Value,
                  Value, Value) { return Value::False(); });
    }

    TEST(AArch64Execution, CallsTrustedHandlerFromAllocatedMachineSSAIR)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<TaggedValueRef, 2> arguments = {TaggedValueRef(lhs),
                                                   TaggedValueRef(rhs)};
        NoSafepointCallInstruction call =
            builder.emplace_instruction<NoSafepointCallInstruction>(
                entry, std::span<const TaggedValueRef>(arguments),
                NativeCallTarget{
                    erase_trusted_handler_target(test_trusted_binary_handler),
                    TrustedHandlerEffects::None});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;

        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*output.graph, assignments, cache,
                                              no_runtime_targets());
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        expected_trusted_handler_thread = context.thread();
        Value lhs_value = Value::from_smi(19);
        Value rhs_value = Value::from_smi(23);
        EXPECT_EQ(
            static_cast<uint64_t>(Value::from_smi(42).as.integer),
            execute_published_jit(code,
                                  {static_cast<uint64_t>(lhs_value.as.integer),
                                   static_cast<uint64_t>(rhs_value.as.integer)},
                                  context.thread()));
        expected_trusted_handler_thread = nullptr;
    }

    TEST(AArch64Execution, SharedLoweringSinksBoxIntoGuardExit)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;
        BytecodeStateOrder state_order(*code_object);

        auto build_graph = [&](CompilationSession &session) {
            auto builder = GraphBuilder::core(session);
            builder.set_bytecode_state_order(state_order);
            Block *entry = builder.emplace_block();
            ParameterInstruction input =
                builder.emplace_parameter<ParameterInstruction>(entry);
            ConstF64Instruction number =
                builder.emplace_instruction<ConstF64Instruction>(
                    entry, std::bit_cast<uint64_t>(1.5));
            BoxF64Instruction box =
                builder.emplace_instruction<BoxF64Instruction>(entry,
                                                               F64Ref(number));
            std::vector<ProgramValueRef> captured(state_order.size(),
                                                  ProgramValueRef(input));
            captured[BytecodeStateOrder::AccumulatorPosition] =
                ProgramValueRef(box);
            auto empty =
                builder.emplace_instruction<NotPresentInstruction>(entry);
            captured.resize(state_order.snapshot_size(),
                            ProgramValueRef(empty));
            SnapshotInstruction snapshot =
                builder.emplace_instruction<SnapshotInstruction>(
                    entry, captured, BytecodePCOffset{0});
            InlineTagGuardInstruction guard =
                builder.emplace_instruction<InlineTagGuardInstruction>(
                    entry, TaggedValueRef(input), SnapshotRef(snapshot),
                    TaggedValueClass::smi());
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(guard));
            return builder.finalize();
        };

        struct Observer : JitCompilationObserver
        {
            std::vector<IRLevel> levels;

            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                EXPECT_EQ(IRLevel::MachineSSA, graph.ir_level());
                levels.push_back(graph.ir_level());
            }

            void on_machine_ir(const ControlFlowGraph &graph,
                               const EffectiveAssignments &) override
            {
                EXPECT_EQ(IRLevel::Machine, graph.ir_level());
                levels.push_back(graph.ir_level());
            }
        };
        const std::vector<IRLevel> expected = {IRLevel::MachineSSA,
                                               IRLevel::Machine};
        CompilationSession session{test::compiler_thread()};
        Observer observer;
        auto allocation = lower_to_aarch64_machine_ir(
            session, *build_graph(session), JitCompilerOptions{&observer});
        ASSERT_TRUE(allocation);
        EXPECT_EQ(expected, observer.levels);
        const RegisterAllocatedCFG &machine = allocation.value();
        const Block *entry = machine.graph->normal_entry_block();
        bool saw_guard = false;
        for(Instruction instruction: entry->instructions())
        {
            EXPECT_NE(InstructionKind::BoxF64, instruction.kind());
            if(instruction.kind() !=
               InstructionKind::InlineTagGuardWithSideExit)
                continue;
            saw_guard = true;
            auto guard =
                instruction.as<InlineTagGuardWithSideExitInstruction>();
            const SideExitRegion &region =
                session.storage()->side_exit_region(guard.side_exit_region());
            ASSERT_EQ(3u, region.instruction_ids().size());
            ASSERT_EQ(InstructionKind::NotPresent,
                      region.instruction_at(1).kind());
            ASSERT_EQ(InstructionKind::BoxF64, region.instruction_at(0).kind());
            auto box = region.instruction_at(0).as<BoxF64Instruction>();
            ASSERT_EQ(2u, region.parameter_ids().size());
            EXPECT_EQ(region.parameter_ids()[0], box.source().instruction_id());
            ASSERT_EQ(2u, guard.side_exit_arguments().size());
            EXPECT_EQ(InstructionKind::ConstF64,
                      session.storage()
                          ->instruction(
                              guard.side_exit_arguments()[0].instruction_id())
                          .kind());
            EXPECT_EQ(guard.value().instruction_id(),
                      guard.side_exit_arguments()[1].instruction_id());
            ResolvedLocation number = machine.assignments.input(
                guard, guard.side_exit_arguments_operand_index);
            ASSERT_TRUE(number.is_register());
            EXPECT_EQ(RegisterClass::SIMD, number.reg().register_class());
        }
        EXPECT_TRUE(saw_guard);

        CompilationSession execution_session{test::compiler_thread()};
        Observer execution_observer;
        CodeCache cache;
        MachineAddress thunk = cl::detail::MachineAddressAccess::from_pointer(
            reinterpret_cast<const void *>(&cl_test_guard_exit));
        auto compiled = compile_to_aarch64(
            execution_session, *build_graph(execution_session), cache, thunk,
            JitCompilerOptions{&execution_observer});
        ASSERT_TRUE(compiled);
        EXPECT_EQ(expected, execution_observer.levels);
        const FrameLayout &expected_layout = machine.assignments.frame_layout();
        EXPECT_TRUE(compiled.value().reference_maps().empty());
        const FrameLayout &layout = compiled.value().frame_layout();
        EXPECT_EQ(expected_layout.incoming_slots(), layout.incoming_slots());
        EXPECT_EQ(expected_layout.spill_slots(), layout.spill_slots());
        EXPECT_EQ(expected_layout.outgoing_slots(), layout.outgoing_slots());
        uint64_t input = static_cast<uint64_t>(Value::from_smi(42).as.integer);
        EXPECT_EQ(input, execute_published_jit(compiled.value(), {input}));
        EXPECT_EQ(static_cast<uint64_t>(Value::Ellipsis().as.integer),
                  execute_published_jit(
                      compiled.value(),
                      {static_cast<uint64_t>(Value::None().as.integer)}));
    }

    TEST(AArch64Execution, LowersOptimizedCorePollsInPlace)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto before = builder.emplace_instruction<PollInstruction>(entry);
        builder.emplace_instruction<ConstInstruction>(entry, Value::None());
        auto unbox = builder.emplace_instruction<UnboxF64Instruction>(
            entry, TaggedValueRef(value));
        auto after = builder.emplace_instruction<PollInstruction>(entry);
        auto neg = builder.emplace_instruction<NegF64Instruction>(
            entry, F64Ref(unbox));
        auto box =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(neg));
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(box));
        ControlFlowGraph *graph = builder.finalize();

        auto optimization = optimize_core_ir(session, *graph);
        ASSERT_TRUE(optimization);
        EXPECT_TRUE(optimization.value());
        ASSERT_EQ(6u, entry->instructions().size());
        EXPECT_EQ(before.id(), entry->instruction_at(0).id());
        EXPECT_EQ(unbox.id(), entry->instruction_at(1).id());
        EXPECT_EQ(after.id(), entry->instruction_at(2).id());
        EXPECT_EQ(0u, graph->reference_map_count());
        EXPECT_EQ("poll", format_instruction(*graph, before));

        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        ASSERT_EQ(IRLevel::MachineSSA, graph->ir_level());
        ASSERT_EQ(2u, graph->reference_map_count());
        ASSERT_EQ(6u, entry->instructions().size());
        EXPECT_EQ(unbox.id(), entry->instruction_at(1).id());
        const auto &output = allocation.value();
        const ControlFlowGraph &machine = *output.graph;
        ASSERT_EQ(2u, machine.reference_map_count());
        const Block *block = machine.normal_entry_block();
        ASSERT_EQ(6u, block->instructions().size());
        EXPECT_EQ(unbox.id(), block->instruction_at(1).id());
        for(uint32_t i = 0; i < 2; ++i)
        {
            const ReferenceMapId id(i);
            const Instruction poll = entry->instruction_at(2 * i);
            ASSERT_EQ(InstructionKind::PollWithRefMap, poll.kind());
            EXPECT_TRUE(poll.may_enter_safepoint());
            EXPECT_EQ(id, poll.reference_map_id());
            EXPECT_TRUE(graph->reference_map(id).empty());
            EXPECT_EQ(poll.id(), block->instruction_at(2 * i).id());
        }
        // Unboxing consumes the only tagged value before the second poll.
        EXPECT_EQ("poll_with_ref_map {reference_map_id = rm0 [x0]}",
                  format_instruction(machine, block->instruction_at(0)));
        EXPECT_EQ("poll_with_ref_map {reference_map_id = rm1 []}",
                  format_instruction(machine, block->instruction_at(2)));
    }

    TEST(AArch64Execution, CorePollPrecedesReturnRegisterCopy)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        builder.emplace_parameter<ParameterInstruction>(entry);
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<PollInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        ControlFlowGraph *graph = builder.finalize();

        ASSERT_TRUE(optimize_core_ir(session, *graph));
        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const Block *block = output.graph->normal_entry_block();
        ASSERT_EQ(3u, block->instructions().size());
        EXPECT_EQ("poll_with_ref_map {reference_map_id = rm0 [x1]}",
                  format_instruction(*output.graph, block->instruction_at(0)));
        ASSERT_EQ(InstructionKind::RegisterMove,
                  block->instruction_at(1).kind());
        auto move = block->instruction_at(1).as<RegisterMoveInstruction>();
        EXPECT_EQ(x1, move.source());
        EXPECT_EQ(x0, move.destination());
    }

    TEST(AArch64Execution, ObserverReceivesMachineGraphWithoutTransfers)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_ssa_ir(const ControlFlowGraph &graph) override
            {
                EXPECT_EQ(IRLevel::MachineSSA, graph.ir_level());
                EXPECT_EQ(0u, graph.reference_map_count());
                saw_ssa = true;
            }

            void on_machine_ir(const ControlFlowGraph &graph,
                               const EffectiveAssignments &assignments) override
            {
                EXPECT_TRUE(saw_ssa);
                EXPECT_EQ(0u, graph.reference_map_count());
                EXPECT_EQ(IRLevel::Machine, graph.ir_level());
                const Block *entry = graph.normal_entry_block();
                ASSERT_EQ(1u, entry->instructions().size());
                Instruction ret = entry->instruction_at(0);
                ASSERT_EQ(InstructionKind::BareReturn, ret.kind());
                EXPECT_EQ(ResolvedLocation::reg(x0), assignments.input(ret, 0));
                saw_machine = true;
            }

            bool saw_ssa = false;
            bool saw_machine = false;
        };
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto input = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(input));
        ControlFlowGraph *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        Observer observer;
        CodeCache cache;
        ASSERT_TRUE(compile_to_aarch64(session, *graph, cache,
                                       no_side_exit_thunk(),
                                       JitCompilerOptions{&observer}));
        EXPECT_TRUE(observer.saw_machine);
    }

    TEST(AArch64Execution, ObserverSeesBothLocationsOfRepeatedCallArgument)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_ir(const ControlFlowGraph &graph,
                               const EffectiveAssignments &assignments) override
            {
                for(Instruction instruction:
                    graph.normal_entry_block()->instructions())
                {
                    if(instruction.kind() != InstructionKind::NoSafepointCall)
                    {
                        continue;
                    }
                    auto call = instruction.as<NoSafepointCallInstruction>();
                    ASSERT_EQ(2u, call.arguments().size());
                    EXPECT_EQ(call.arguments()[0].instruction_id(),
                              call.arguments()[1].instruction_id());
                    const size_t first = call.arguments_operand_index;
                    EXPECT_EQ(ResolvedLocation::reg(x1),
                              assignments.input(call, first));
                    EXPECT_EQ(ResolvedLocation::reg(x2),
                              assignments.input(call, first + 1));
                    saw_call = true;
                }
            }
            bool saw_call = false;
        };
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto input = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{TaggedValueRef(input), TaggedValueRef(input)};
        auto call = builder.emplace_instruction<NativeCallInstruction>(
            entry, args,
            NativeCallTarget{
                erase_trusted_handler_target(test_trusted_binary_handler),
                TrustedHandlerEffects::None});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        ControlFlowGraph *graph = builder.finalize();
        Observer observer;
        CodeCache cache;
        ASSERT_TRUE(compile_to_aarch64(session, *graph, cache,
                                       no_side_exit_thunk(),
                                       JitCompilerOptions{&observer}));
        EXPECT_TRUE(observer.saw_call);
    }

    TEST(AArch64Execution, MachineComparisonFusionRespectsCopiesAndEdgeUses)
    {
        enum class Use
        {
            BranchOnly,
            Coalesced,
            TrueEdge,
            FalseEdge,
            MovedCondition
        };
        for(Use use: {Use::BranchOnly, Use::Coalesced, Use::TrueEdge,
                      Use::FalseEdge, Use::MovedCondition})
        {
            SCOPED_TRACE(static_cast<int>(use));
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine_ssa(session);
            Block *entry = builder.emplace_block();
            auto lhs = builder.emplace_parameter<ParameterInstruction>(entry);
            auto rhs = builder.emplace_parameter<ParameterInstruction>(entry);
            auto comparison = builder.emplace_instruction<IsInstruction>(
                entry, TaggedValueRef(lhs), TaggedValueRef(rhs));

            // The successor returns the boolean in x0. Defining it there
            // coalesces the edge, while defining it in x2 forces a helper.
            bool coalesced = use == Use::Coalesced;
            auto fixed = [](PhysicalRegister reg) {
                return LocationRequirement::fixed(PhysicalLocation::reg(reg));
            };
            std::vector<InstructionAllocationConstraints> overrides;
            auto make_arm = [&](Use arm, Value fallback) -> BlockEdge * {
                Block *target = builder.emplace_block();
                if(use == arm || (coalesced && arm == Use::TrueEdge))
                {
                    auto parameter =
                        builder.emplace_parameter<ParameterInstruction>(target);
                    overrides.emplace_back(
                        parameter, std::vector<ProgramValueUseConstraint>{},
                        ResultConstraint{AccessTiming::Late, fixed(x0)});
                    builder.emplace_instruction<BareReturnInstruction>(
                        target, TaggedValueRef(parameter));
                    std::array args{ProgramValueRef(comparison)};
                    return builder.make_block_edge(entry, target, args);
                }
                auto constant = builder.emplace_instruction<ConstInstruction>(
                    target, fallback);
                builder.emplace_instruction<BareReturnInstruction>(
                    target, TaggedValueRef(constant));
                return builder.make_block_edge(entry, target);
            };
            BlockEdge *yes = make_arm(Use::TrueEdge, Value::from_smi(19));
            BlockEdge *no = make_arm(Use::FalseEdge, Value::from_smi(23));
            auto branch =
                builder.emplace_instruction<ConditionalBranchInstruction>(
                    entry, TaggedValueRef(comparison), yes, no);
            ControlFlowGraph *graph = builder.finalize();
            auto constraints_result =
                make_aarch64_allocation_constraints(*graph);
            ASSERT_TRUE(constraints_result);
            const AllocationConstraints &platform = constraints_result.value();
            for(const InstructionAllocationConstraints &constraint:
                platform.instruction_overrides())
            {
                if(constraint.instruction_id() == comparison.id())
                {
                    overrides.emplace_back(
                        comparison, std::vector<ProgramValueUseConstraint>{},
                        ResultConstraint{AccessTiming::Late,
                                         fixed(coalesced ? x0 : x2)},
                        constraint.temporaries());
                }
                else
                {
                    overrides.push_back(constraint);
                }
            }
            if(use == Use::MovedCondition)
            {
                overrides.emplace_back(branch,
                                       std::vector<ProgramValueUseConstraint>{
                                           {branch.condition_operand_index,
                                            AccessTiming::Early, fixed(x3)}});
            }
            AllocationConstraints constraints(platform.target(),
                                              std::move(overrides));
            Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
                regalloc::allocate_and_materialize(session, *graph,
                                                   constraints);
            ASSERT_TRUE(allocation);
            const auto &output = allocation.value();
            const auto &assignments = output.assignments;
            const Block *rebuilt = output.graph->normal_entry_block();
            auto terminal =
                rebuilt->instruction_at(rebuilt->instructions().size() - 1)
                    .as<ConditionalBranchInstruction>();
            ASSERT_EQ(branch.id(),
                      output.assignments.original_id(terminal.id()));
            if(coalesced)
            {
                ASSERT_EQ(3u, output.graph->blocks().size());
                ASSERT_EQ(ResolvedLocation::reg(x0),
                          assignments.result(comparison.id()));
                ASSERT_EQ(yes->arguments(), terminal.true_edge()->arguments());
            }
            if(use == Use::TrueEdge || use == Use::FalseEdge)
            {
                const Block *helper =
                    (use == Use::TrueEdge ? terminal.true_edge()
                                          : terminal.false_edge())
                        ->target();
                ASSERT_EQ(InstructionKind::RegisterMove,
                          helper->instruction_at(0).kind());
            }

            CodeCache cache;
            Result<PublishedCode, JitCodeError> emission =
                emit_aarch64_from_cfg(*output.graph, assignments, cache,
                                      no_runtime_targets());
            ASSERT_TRUE(emission);
            const PublishedCode &code = emission.value();
            size_t index = first_conditional_branch_index(code);
            if(use == Use::MovedCondition)
            {
                ASSERT_EQ(InstructionKind::RegisterMove,
                          rebuilt->instruction_at(1).kind());
                ASSERT_EQ(ResolvedLocation::reg(x3),
                          assignments.input(terminal,
                                            terminal.condition_operand_index));
                // CMP, boolean materialization, MOV, TST, branch. The old
                // register still holds the same value, so check TST's Rn.
                ASSERT_EQ(6u, index);
                const void *instructions =
                    reinterpret_cast<const void *>(code.entry().bits());
                EXPECT_EQ(x3.number(),
                          (instruction_at(instructions, index - 1) >> 5) & 31u);
            }
            else
            {
                EXPECT_EQ(use == Use::BranchOnly ? 1u : 4u, index);
            }
            uint64_t a = static_cast<uint64_t>(Value::from_smi(7).as.integer);
            uint64_t b = static_cast<uint64_t>(Value::from_smi(8).as.integer);
            Value expected_true = (coalesced || use == Use::TrueEdge)
                                      ? Value::True()
                                      : Value::from_smi(19);
            Value expected_false =
                use == Use::FalseEdge ? Value::False() : Value::from_smi(23);
            EXPECT_EQ(static_cast<uint64_t>(expected_true.as.integer),
                      execute_published_jit(code, {a, a}));
            EXPECT_EQ(static_cast<uint64_t>(expected_false.as.integer),
                      execute_published_jit(code, {a, b}));
        }
    }

    TEST(AArch64Execution, MachineComparisonUsesMovedInputsAndTemporary)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto lhs = builder.emplace_parameter<ParameterInstruction>(entry);
        auto rhs = builder.emplace_parameter<ParameterInstruction>(entry);
        auto comparison = builder.emplace_instruction<IsInstruction>(
            entry, TaggedValueRef(lhs), TaggedValueRef(rhs));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(comparison));
        ControlFlowGraph *graph = builder.finalize();

        // Move lhs out of x0 and overwrite it with rhs. Looking up the
        // definition of lhs at the comparison would compare rhs to itself.
        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &platform = constraints_result.value();
        std::vector<InstructionAllocationConstraints> overrides =
            platform.instruction_overrides();
        for(InstructionAllocationConstraints &constraint: overrides)
        {
            if(constraint.instruction_id() == comparison.id())
            {
                constraint = InstructionAllocationConstraints(
                    comparison,
                    {{comparison.lhs_operand_index, AccessTiming::Early,
                      LocationRequirement::fixed(PhysicalLocation::reg(x2))},
                     {comparison.rhs_operand_index, AccessTiming::Early,
                      LocationRequirement::fixed(PhysicalLocation::reg(x0))}},
                    constraint.result_override(), constraint.temporaries());
            }
        }
        AllocationConstraints constraints(platform.target(),
                                          std::move(overrides));
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        ASSERT_EQ(InstructionKind::RegisterMove,
                  output.graph->normal_entry_block()->instruction_at(0).kind());
        ASSERT_EQ(ResolvedLocation::reg(x0), assignments.result(lhs.id()));
        ASSERT_EQ(ResolvedLocation::reg(x2),
                  assignments.input(comparison, comparison.lhs_operand_index));
        ASSERT_EQ(ResolvedLocation::reg(x0),
                  assignments.input(comparison, comparison.rhs_operand_index));
        ASSERT_NE(assignments.result(comparison.id()),
                  assignments.temporary(comparison.id(), 0));

        CodeCache cache;
        Result<PublishedCode, JitCodeError> emission = emit_aarch64_from_cfg(
            *output.graph, assignments, cache, no_runtime_targets());
        ASSERT_TRUE(emission);
        uint64_t a = static_cast<uint64_t>(Value::from_smi(7).as.integer);
        uint64_t b = static_cast<uint64_t>(Value::from_smi(8).as.integer);
        EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer),
                  execute_published_jit(emission.value(), {a, a}));
        EXPECT_EQ(static_cast<uint64_t>(Value::False().as.integer),
                  execute_published_jit(emission.value(), {a, b}));
    }

    TEST(AArch64Execution, RejectsUnencodableFloatSpill)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        // The first eight-byte slot beyond the signed nine-bit offset.
        builder.emplace_instruction<RegisterStoreStackInstruction>(
            entry, StackOffset(-264), v0);
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, entry));
        CodeCache cache;
        auto result = emit_aarch64_from_cfg(
            *builder.finalize(),
            EffectiveAssignments({}, {}, FrameLayout(0, 0, 0)), cache,
            no_runtime_targets());
        ASSERT_FALSE(result);
        EXPECT_EQ(JitCodeError::StackOffsetOutOfRange, result.error());
    }

    TEST(AArch64Execution, BoxesWithManyInterpreterLocalsWithoutSpilling)
    {
        PythonJitExecutionFixture fixture;
        std::wstring source = L"def calculate(a, b):\n";
        for(int i = 0; i < 34; ++i)
        {
            source += L"    var" + std::to_wstring(i) + L" = a\n";
        }
        source += LR"(    difference = a - b
    total = a + b
    if total is a:
        return a
    return difference

def invoke(a, b): return calculate(a, b)
calculate(5.0, 2.0)
)";
        fixture.execute_module(source.c_str());
        ASSERT_FALSE(fixture.thread()->has_pending_exception());
        ASSERT_TRUE(fixture.jit_compile(L"calculate"));
        ASSERT_EQ(0u, fixture.code_object(L"calculate")
                          ->get_jit_code()
                          ->frame_layout()
                          .frame_size_in_slots());
        ThreadState *thread = fixture.thread();
        StackRoot<TValue<Float>> lhs(thread,
                                     thread->make_object_value<Float>(5.0));
        StackRoot<TValue<Float>> rhs(thread,
                                     thread->make_object_value<Float>(2.0));
        thread->get_machine()->clear_safepoint_request();
        thread->set_trace_interpreter_instructions(true);
        testing::internal::CaptureStderr();
        StackRoot<Value> result(
            thread, fixture.call(L"invoke", lhs.raw_value(), rhs.raw_value()));
        std::string trace = testing::internal::GetCapturedStderr();
        thread->set_trace_interpreter_instructions(false);
        EXPECT_NE(std::string::npos, trace.find(">>> enter invoke\n")) << trace;
        EXPECT_EQ(std::string::npos, trace.find(">>> enter calculate\n"))
            << trace;
        ASSERT_TRUE(has_native_layout<Float>(result.raw_value()));
        EXPECT_DOUBLE_EQ(3.0, result.raw_value().get_ptr<Float>()->value());
    }

    TEST(AArch64Execution, KeepsDifferenceInRegisterWhileBoxingBeforeBranch)
    {
        class Observer : public JitCompilationObserver
        {
        public:
            void on_machine_ir(const ControlFlowGraph &graph,
                               const EffectiveAssignments &) override
            {
                const Block *entry = graph.normal_entry_block();
                // The difference must survive boxing the sum.
                ASSERT_FALSE(entry->instructions().empty());
                ASSERT_EQ(
                    InstructionKind::ConditionalBranch,
                    entry->instruction_at(entry->instructions().size() - 1)
                        .kind());
                for(Instruction instruction: entry->instructions())
                {
                    if(instruction.kind() == InstructionKind::BoxF64)
                        saw_box = true;
                }
            }
            bool saw_box = false;
        };

        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def calculate(a, b):
    difference = a - b
    total = a + b
    if total is a:
        return a
    return difference

def invoke(a, b): return calculate(a, b)
calculate(5.0, 2.0)
)");
        Observer observer;
        ASSERT_TRUE(
            fixture.jit_compile(L"calculate", JitCompilerOptions{&observer}));
        ASSERT_TRUE(observer.saw_box);
        ASSERT_TRUE(fixture.is_jit_compiled(L"calculate"));
        ThreadState *thread = fixture.thread();
        StackRoot<TValue<Float>> lhs(thread,
                                     thread->make_object_value<Float>(3.25));
        StackRoot<TValue<Float>> rhs(thread,
                                     thread->make_object_value<Float>(1.0));
        CodeObject *code = fixture.code_object(L"calculate");
        JitCodeObject *compiled = code->get_jit_code();
        EXPECT_TRUE(compiled->reference_maps().empty());
        ASSERT_EQ(0u, compiled->frame_layout().frame_size_in_slots());
        thread->get_machine()->clear_safepoint_request();
        thread->set_trace_interpreter_instructions(true);
        testing::internal::CaptureStderr();
        StackRoot<Value> native_result(
            thread, fixture.call(L"invoke", lhs.raw_value(), rhs.raw_value()));
        std::string trace = testing::internal::GetCapturedStderr();
        thread->set_trace_interpreter_instructions(false);
        EXPECT_NE(std::string::npos, trace.find(">>> enter invoke\n")) << trace;
        EXPECT_EQ(std::string::npos, trace.find(">>> enter calculate\n"))
            << trace;
        ASSERT_TRUE(has_native_layout<Float>(native_result.raw_value()));
        EXPECT_DOUBLE_EQ(2.25,
                         native_result.raw_value().get_ptr<Float>()->value());
    }

    TEST(AArch64Execution,
         RebuiltBackendEntersNativeCodeAndResumesAtSubtraction)
    {
        PythonJitExecutionFixture fixture;
        fixture.execute_module(LR"(
def subtract(a, b):
    return a - b

def invoke(a, b):
    return subtract(a, b)

subtract(5.0, 2.0)
)");
        ASSERT_TRUE(fixture.jit_compile(L"subtract"));
        ASSERT_TRUE(fixture.is_jit_compiled(L"subtract"));
        ASSERT_EQ(0u, fixture.code_object(L"subtract")
                          ->get_jit_code()
                          ->frame_layout()
                          .frame_size_in_slots());
        ThreadState *thread = fixture.thread();
        std::string trace;
        auto invoke = [&](Value a, Value b) {
            thread->get_machine()->clear_safepoint_request();
            thread->set_trace_interpreter_instructions(true);
            testing::internal::CaptureStderr();
            Value result = fixture.call(L"invoke", a, b);
            trace = testing::internal::GetCapturedStderr();
            thread->set_trace_interpreter_instructions(false);
            EXPECT_NE(std::string::npos, trace.find(">>> enter invoke\n"))
                << trace;
            EXPECT_FALSE(thread->has_pending_exception());
            return result;
        };

        StackRoot<TValue<Float>> lhs(thread,
                                     thread->make_object_value<Float>(3.25));
        StackRoot<TValue<Float>> rhs(thread,
                                     thread->make_object_value<Float>(1.0));
        StackRoot<Value> difference(thread,
                                    invoke(lhs.raw_value(), rhs.raw_value()));
        EXPECT_EQ(std::string::npos, trace.find(">>> enter subtract\n"))
            << trace;
        ASSERT_TRUE(has_native_layout<Float>(difference.raw_value()));
        EXPECT_DOUBLE_EQ(2.25,
                         difference.raw_value().get_ptr<Float>()->value());

        // An integer fails the float guard. Resume at the subtraction,
        // bypassing the bytecode entry and its initial accumulator load.
        EXPECT_EQ(Value::from_smi(15),
                  invoke(Value::from_smi(19), Value::from_smi(4)));
        EXPECT_NE(std::string::npos,
                  trace.find(">>> enter subtract\n    5 Sub "))
            << trace;
    }

    TEST(AArch64Execution, KeepsF64ValuesInRegistersAcrossRepeatedBoxing)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        CodeObject *code_object = context.compile_file(L"pass\n");
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code_object));
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_instruction<ConstF64Instruction>(
            entry, std::bit_cast<uint64_t>(2.5));
        auto other = builder.emplace_instruction<ConstF64Instruction>(
            entry, std::bit_cast<uint64_t>(3.25));
        builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(other));
        auto sum = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(value), F64Ref(value));
        // The first value is dead. Keep only its sum live across another call.
        auto next = builder.emplace_instruction<ConstF64Instruction>(
            entry, std::bit_cast<uint64_t>(4.5));
        builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(next));
        auto doubled = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(sum), F64Ref(sum));
        auto result = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(doubled));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();
        auto constraints = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints);
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph,
                                               constraints.value());
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        EXPECT_EQ(0u, output.assignments.frame_layout().spill_slots());
        CodeCache cache;
        Result<PublishedCode, JitCodeError> emission = emit_aarch64_from_cfg(
            *output.graph, assignments, cache, stub_targets(context));
        ASSERT_TRUE(emission);
        Value boxed_result;
        boxed_result.as.integer = static_cast<int64_t>(
            execute_published_jit(emission.value(), {}, context.thread()));
        StackRoot<Value> owned_result(context.thread(), boxed_result);
        ASSERT_TRUE(has_native_layout<Float>(owned_result.raw_value()));
        EXPECT_DOUBLE_EQ(10.0,
                         owned_result.raw_value().get_ptr<Float>()->value());
        EXPECT_FALSE(context.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, BoxesF64AcrossAllocatedNativeCalls)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        StackRoot<TValue<Float>> lhs(
            context.thread(), context.thread()->make_object_value<Float>(2.5));
        StackRoot<TValue<Float>> rhs(
            context.thread(), context.thread()->make_object_value<Float>(3.25));
        CodeObject *code_object = context.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 2;
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code_object));
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs_parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs_parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        UnboxF64Instruction unboxed_lhs =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(lhs_parameter));
        UnboxF64Instruction unboxed_rhs =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(rhs_parameter));
        builder.emplace_instruction<BoxF64Instruction>(entry,
                                                       F64Ref(unboxed_lhs));
        AddF64Instruction sum = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(unboxed_rhs), F64Ref(unboxed_rhs));
        BoxF64Instruction result =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(sum));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;

        CodeCache cache;
        auto emission = emit_aarch64_from_cfg(*output.graph, assignments, cache,
                                              stub_targets(context));
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        Value boxed_result;
        boxed_result.as.integer = static_cast<int64_t>(execute_published_jit(
            code,
            {static_cast<uint64_t>(lhs.raw_value().as.integer),
             static_cast<uint64_t>(rhs.raw_value().as.integer)},
            context.thread()));
        StackRoot<Value> owned_result(context.thread(), boxed_result);

        ASSERT_TRUE(has_native_layout<Float>(owned_result.raw_value()));
        EXPECT_DOUBLE_EQ(6.5,
                         owned_result.raw_value().get_ptr<Float>()->value());
        EXPECT_NE(lhs.raw_value(), owned_result.raw_value());
        EXPECT_NE(rhs.raw_value(), owned_result.raw_value());
        EXPECT_FALSE(context.thread()->has_pending_exception());
    }

    TEST(AArch64Execution, CallsGeneratedLeafFunction)
    {
        CodeCache cache;
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();

        assembler.emit_arithmetic_reg(ArithmeticOp::Add, XRegister(0),
                                      XRegister(0), XRegister(1));
        assembler.emit_ret();

        Result<CodeAllocation, JitCodeError> finalization =
            emitter.finalize(cache);
        ASSERT_TRUE(finalization);
        CodeAllocation allocation = std::move(finalization).value();

        PublishedCode code =
            publish_allocation(cache, allocation, emitter.tagged_value_count());

        using Function = int64_t (*)(int64_t, int64_t);
        Function function = reinterpret_cast<Function>(code.entry().bits());
        EXPECT_EQ(42, function(19, 23));
    }

    TEST(AArch64Execution, CallsGeneratedFunctionWithBranches)
    {
        CodeCache cache;
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();
        Label done = emitter.make_label();

        assembler.cmp(XRegister(0), XRegister(1));
        assembler.emit_b_conditional_immediate(
            AArch64Condition::SignedGreaterOrEqual, 12);
        assembler.emit_arithmetic_reg(ArithmeticOp::Sub, XRegister(0),
                                      XRegister(1), XRegister(0));
        assembler.b(done);
        assembler.emit_arithmetic_reg(ArithmeticOp::Sub, XRegister(0),
                                      XRegister(0), XRegister(1));
        emitter.resolve(done);
        assembler.emit_ret();

        Result<CodeAllocation, JitCodeError> finalization =
            emitter.finalize(cache);
        ASSERT_TRUE(finalization);
        CodeAllocation allocation = std::move(finalization).value();

        PublishedCode code =
            publish_allocation(cache, allocation, emitter.tagged_value_count());

        using Function = int64_t (*)(int64_t, int64_t);
        Function function = reinterpret_cast<Function>(code.entry().bits());
        EXPECT_EQ(5, function(9, 4));
        EXPECT_EQ(5, function(4, 9));
        EXPECT_EQ(0, function(7, 7));
    }

    TEST(AArch64Execution, LoadsAndRewritesValueFromPreferredConstantPool)
    {
        CodeCache cache;
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();
        assembler.ldr(XRegister(0), Value::True());
        assembler.emit_ret();

        Result<CodeAllocation, JitCodeError> finalization =
            emitter.finalize(cache);
        ASSERT_TRUE(finalization);
        CodeAllocation allocation = std::move(finalization).value();

        PublishedCode code =
            publish_allocation(cache, allocation, emitter.tagged_value_count());

        using Function = uint64_t (*)();
        Function function = reinterpret_cast<Function>(code.entry().bits());
        EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer), function());

        code.tagged_values()[0] = Value::False();
        EXPECT_EQ(static_cast<uint64_t>(Value::False().as.integer), function());
    }

    TEST(AArch64Execution, LoadsAndRewritesValueFromFarConstantPool)
    {
        CodeCache cache;
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::FarPageRelative);
        AArch64Emitter &emitter = assembler.emitter();
        assembler.ldr(XRegister(0), Value::True());
        assembler.emit_ret();

        constexpr size_t PaddingSize = 2 * 1024 * 1024;
        for(size_t emitted = 0; emitted < PaddingSize;
            emitted += sizeof(uint32_t))
        {
            assembler.emit_ret();
        }

        Result<CodeAllocation, JitCodeError> finalization =
            emitter.finalize(cache);
        ASSERT_TRUE(finalization);
        CodeAllocation allocation = std::move(finalization).value();

        PublishedCode code =
            publish_allocation(cache, allocation, emitter.tagged_value_count());

        using Function = uint64_t (*)();
        Function function = reinterpret_cast<Function>(code.entry().bits());
        EXPECT_EQ(static_cast<uint64_t>(Value::True().as.integer), function());

        code.tagged_values()[0] = Value::False();
        EXPECT_EQ(static_cast<uint64_t>(Value::False().as.integer), function());
    }

    TEST(AArch64Execution, RetriesFarPoolForLargeCacheSlab)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        CodeObject *code_object = context.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 0;

        constexpr uint64_t NegativeZeroBits = 0x8000000000000000;
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code_object));
        Block *entry = builder.emplace_block();
        auto constant = builder.emplace_instruction<ConstF64Instruction>(
            entry, NegativeZeroBits);
        auto boxed = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(constant));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(boxed));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;

        CodeCache cache(2 * CodeCache::DefaultSlabSize);
        auto emission = emit_aarch64_from_cfg(*output.graph, assignments, cache,
                                              stub_targets(context));
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        ASSERT_EQ(sizeof(NegativeZeroBits), code.constant_pool().size());
        const void *instructions =
            reinterpret_cast<const void *>(code.entry().bits());
        EXPECT_EQ(0x90000000u, instruction_at(instructions, 2) & 0x9f000000u);
        EXPECT_EQ(0x91000000u, instruction_at(instructions, 3) & 0xffc00000u);

        Value result;
        result.as.integer = static_cast<int64_t>(
            execute_published_jit(code, {}, context.thread()));
        StackRoot<Value> owned_result(context.thread(), result);
        ASSERT_TRUE(has_native_layout<Float>(owned_result.raw_value()));
        EXPECT_EQ(NegativeZeroBits,
                  std::bit_cast<uint64_t>(
                      owned_result.raw_value().get_ptr<Float>()->value()));
        EXPECT_FALSE(context.thread()->has_pending_exception());
    }
}  // namespace cl::jit
