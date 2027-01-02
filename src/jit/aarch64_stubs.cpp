#include "jit/aarch64_stubs.h"
#include "builtin_types/float.h"
#include "gc/write_barrier.h"
#include "jit/aarch64_assembler.h"
#include "jit/aarch64_jit_registers.h"
#include "jit/aarch64_transition.h"
#include "object_model/class_object.h"
#include "runtime/machine_address_internal.h"
#include "runtime/thread_state.h"
#include <cstring>

namespace cl::jit
{
    namespace
    {
        CodeCache make_stub_cache()
        {
            auto memory = make_preferred_code_memory();
            const size_t page_size = memory->page_size();
            return CodeCache(std::move(memory), page_size);
        }

        // LR, X1-X15, D0-D7 and D16-D29. box_float can request collection
        // but cannot poll, collect or reenter while these saves are untraced.
        constexpr int CallerSaveBytes = (16 + 8 + 14) * 8;
        static_assert(CallerSaveBytes % 16 == 0);

        void transfer_callers(AArch64MacroAssembler &a, LoadStoreOp op)
        {
            // Save LR in the X0 slot. The caller handles X0 separately.
            a.emit_load_store_pair(op, XRegister(30), XRegister(1), xsp, 0);
            for(int i = 2; i < 16; i += 2)
                a.emit_load_store_pair(op, XRegister(i), XRegister(i + 1), xsp,
                                       i * 8);
            int offset = 16 * 8;
            for(int i = 0; i < 30; i += 2)
            {
                if(i >= 8 && i < 16)
                    continue;  // D8-D15 are callee-saved.
                a.emit_load_store_pair(op, DRegister(i), DRegister(i + 1), xsp,
                                       offset);
                offset += 16;
            }
        }

        // D0 -> X0, preserving the managed register set except X0, LR and
        // reserved scratch registers. The comparison also destroys NZCV.
        void emit_box_f64(AArch64MacroAssembler &a, ThreadState &thread)
        {
            static_assert(sizeof(Float) == value_ptr_granularity &&
                          sizeof(Float) < LargeAllocationSize);
            static_assert(Float::mobility == Mobility::Movable);
            static_assert(Float::native_object_size_kind ==
                          ObjectSizeKind::StaticSize);
            static_assert(Shape::mobility == Mobility::Stable);
            static_assert(!Float::may_initialize_young_references);
            static_assert(CL_OFFSETOF(Object, shape) == 8 &&
                          CL_OFFSETOF(Object, overflow_storage) == 16);
            assert(Float::value_offset() == 24);
            // Only the canonical class's permanently rooted, nonmoving shape
            // survives here. Never retain the representative young object.
            Float *sample = thread.make_object_raw<Float>(0.0);
            assert(!sample->is_forwarded() && !sample->is_non_moving() &&
                   is_young(sample->generation_state()));
            assert(sample->get_shape() ==
                   thread.class_for_native_layout(Float::native_layout)
                       ->get_instance_root_shape());
            assert(sample->get_shape()->is_non_moving());
            assert(sample->overflow_storage.get() == nullptr);
            uint64_t words[2];
            std::memcpy(words, sample, sizeof(words));
            constexpr XRegister result(0), header(16), temp(17),
                ts = AArch64ThreadStateRegister;
            constexpr size_t current = ThreadState::young_cursor_offset() +
                                       BumpCursor::current_offset();
            constexpr size_t end =
                ThreadState::young_cursor_offset() + BumpCursor::end_offset();
            Label slow = a.emitter().make_label();
            // Both bounds have the collectible tag and differ by whole
            // granules.
            a.ldr(result, ts, current);
            a.ldr(temp, ts, end);
            a.cmp(result, temp);
            a.b(AArch64Condition::Equal, slow);
            a.emit_arithmetic_imm12(ArithmeticOp::Add, temp, result,
                                    sizeof(Float));
            a.str(temp, ts, current);
            // Six fixed-width instructions up to the adjacent header/shape
            // pair.
            a.emit_ldr_literal_immediate_19(header, 6 * 4);
            a.emit_ldr_literal_immediate_19(temp, 5 * 4 + 8);
            a.emit_load_store_pair(LoadStoreOp::Store, header, temp, result, 0);
            a.emit_load_store_unsigned_offset(
                LoadStoreOp::Store, xzr, result,
                CL_OFFSETOF(Object, overflow_storage));
            a.str(DRegister(0), result, Float::value_offset());
            a.emit_ret();
            a.emitter().emit_bytes(words, sizeof(words));

            a.emitter().resolve(slow);
            a.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp,
                                    CallerSaveBytes);
            transfer_callers(a, LoadStoreOp::Store);
            a.mov(result, ts);
            a.bl(cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&box_float)));
            transfer_callers(a, LoadStoreOp::Load);
            a.emit_arithmetic_imm12(ArithmeticOp::Add, xsp, xsp,
                                    CallerSaveBytes);
            a.emit_ret();
        }

        // X17 carries an unremembered old owner. Recording it cannot
        // safepoint or re-enter. Unlike boxing, X0 is live across this call.
        void emit_remember(AArch64MacroAssembler &a)
        {
            constexpr int save_bytes = CallerSaveBytes + 16;
            a.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp, save_bytes);
            transfer_callers(a, LoadStoreOp::Store);
            a.str(XRegister(0), xsp, CallerSaveBytes);
            a.mov(XRegister(0), AArch64ThreadStateRegister);
            a.mov(XRegister(1), XRegister(17));
            a.bl(cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&barrier_detail::remember)));
            a.ldr(XRegister(0), xsp, CallerSaveBytes);
            transfer_callers(a, LoadStoreOp::Load);
            a.emit_arithmetic_imm12(ArithmeticOp::Add, xsp, xsp, save_bytes);
            a.emit_ret();
        }

        // Save every allocator-visible register at its architectural index.
        // Even callee-saved GPRs must reload any pointers rewritten by GC.
        void transfer_poll_registers(AArch64MacroAssembler &a, LoadStoreOp op)
        {
            static_assert(ThreadState::transition_execution_context_offset() ==
                          0);
            static_assert(TransitionExecutionContext::register_file_offset() ==
                          0);
            static_assert(TransitionExecutionContext::GprSlotCount ==
                          AArch64TransitionSIMDBase);
            constexpr XRegister thread = AArch64ThreadStateRegister;
            for(int i = 0; i < 16; i += 2)
                a.emit_load_store_pair(op, XRegister(i), XRegister(i + 1),
                                       thread, i * 8);
            for(int i: {19, 21, 23, 26})
                a.emit_load_store_pair(op, XRegister(i), XRegister(i + 1),
                                       thread, i * 8);
            a.emit_load_store_unsigned_offset(op, XRegister(28), thread,
                                              28 * 8);
            for(int i = 0; i < 30; i += 2)
            {
                if(i >= 8 && i < 16)
                    continue;
                a.emit_load_store_pair(op, DRegister(i), DRegister(i + 1),
                                       thread,
                                       (AArch64TransitionSIMDBase + i) * 8);
            }
        }

        void poll_safepoint(ThreadState *thread) { thread->poll_safepoint(); }

        void emit_poll(AArch64MacroAssembler &a)
        {
            // The saved LR identifies the compiled caller's exact map.
            a.push_frame_record();
            transfer_poll_registers(a, LoadStoreOp::Store);
            a.mov(XRegister(0), AArch64ThreadStateRegister);
            a.bl(cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&poll_safepoint)));
            transfer_poll_registers(a, LoadStoreOp::Load);
            a.pop_frame_record();
            a.emit_ret();
        }
    }  // namespace
    AArch64Stubs::AArch64Stubs() : cache_(make_stub_cache()) {}

    Result<MachineAddress, JitCodeError>
    AArch64Stubs::publish(AArch64MacroAssembler &assembler)
    {
        // Stub code has no JitCodeObject to trace a managed constant pool.
        assert(assembler.emitter().tagged_value_count() == 0);
        CodeAllocation allocation =
            CL_TRY(assembler.emitter().finalize(cache_));
        CL_TRY(cache_.publish(allocation));
        return Result<MachineAddress, JitCodeError>::ok(
            allocation.code.execute_address());
    }

    Result<void, JitCodeError> AArch64Stubs::initialize(ThreadState &thread)
    {
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        emit_box_f64(assembler, thread);
        const MachineAddress box_f64 = CL_TRY(publish(assembler));

        AArch64MacroAssembler poll_assembler(AArch64ValuePoolMode::NearLiteral);
        emit_poll(poll_assembler);
        const MachineAddress poll = CL_TRY(publish(poll_assembler));

        AArch64MacroAssembler remember_assembler(
            AArch64ValuePoolMode::NearLiteral);
        emit_remember(remember_assembler);
        const MachineAddress remember = CL_TRY(publish(remember_assembler));
        entries_ = AArch64StubEntries{box_f64, poll, remember};
        return Result<void, JitCodeError>::ok();
    }
}  // namespace cl::jit
