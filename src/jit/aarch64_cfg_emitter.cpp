#include "jit/aarch64_cfg_emitter.h"

#include "builtin_types/float.h"
#include "bytecode/code_object.h"
#include "interpreter_offsets.h"
#include "jit/aarch64_assembler.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/aarch64_jit_registers.h"
#include "jit/aarch64_transition.h"
#include "jit/block_order.h"
#include "jit/control_flow_graph.h"
#include "jit/emission_assignments.h"
#include "jit/instruction.h"
#include "jit/jit_code_object.h"
#include "jit/transition_program_emitter.h"
#include "object_model/object.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "runtime/fatal.h"
#include "runtime/interpreter.h"
#include "runtime/machine_address_internal.h"
#include "runtime/reference_map_table.h"

#include <absl/container/flat_hash_map.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    Result<void, JitCodeError>
    add_aarch64_reference_map(ReferenceMapTableBuilder &builder,
                              MachineAddress pc,
                              std::span<const ResolvedLocation> locations)
    {
        constexpr int32_t slot_bytes = sizeof(Value);
        uint32_t mask = 0;
        std::vector<int32_t> slots;
        for(ResolvedLocation location: locations)
        {
            if(location.is_register())
            {
                const PhysicalRegister reg = location.reg();
                if(reg.register_class() != RegisterClass::GPR ||
                   reg.number() >= 32)
                    fatal("invalid AArch64 reference map register");
                mask |= uint32_t{1} << reg.number();
            }
            else
            {
                const int32_t offset = location.stack().byte_offset();
                if(offset % slot_bytes != 0)
                    fatal("unaligned AArch64 reference map slot");
                slots.push_back(offset / slot_bytes);
            }
        }
        if(!builder.add(pc, slots, mask))
            return Result<void, JitCodeError>::error(
                JitCodeError::ReferenceMapTooLarge);
        return Result<void, JitCodeError>::ok();
    }

    void ReferenceMapBindings::bind(AArch64MacroAssembler &assembler,
                                    Label continuation, ReferenceMapId id)
    {
        assembler.emitter().resolve(continuation);
        pending_.push_back({continuation, id});
    }

    Result<ReferenceMapTable, JitCodeError>
    ReferenceMapBindings::finalize(const ControlFlowGraph &graph,
                                   AArch64MacroAssembler &assembler,
                                   MachineAddress code_address) const
    {
        ReferenceMapTableBuilder builder;
        for(const auto &[continuation, id]: pending_)
        {
            const MachineAddress pc = code_address.offset_by(
                assembler.emitter().label_offset(continuation));
            CL_TRY(add_aarch64_reference_map(builder, pc,
                                             graph.reference_map(id)));
        }
        return Result<ReferenceMapTable, JitCodeError>::ok(builder.finalize());
    }

    namespace
    {
        constexpr XRegister Scratch0(16);
        constexpr XRegister Scratch1(17);

        using BlockLabels = absl::flat_hash_map<const Block *, Label>;
        enum class ConsumedInstructionCount : size_t
        {
            One = 1,
            Two = 2,
        };

        Label block_label(const BlockLabels &labels, const Block *block)
        {
            assert(block != nullptr);
            return labels.at(block);
        }

        XRegister gpr(ResolvedLocation location)
        {
            if(!location.is_register())
            {
                fatal("AArch64 emitter requires a register-mapped value");
            }
            PhysicalRegister reg = location.reg();
            if(reg.register_class() != RegisterClass::GPR)
            {
                fatal("AArch64 emitter requires a GPR-mapped value");
            }
            return XRegister(reg.number());
        }

        DRegister f64(ResolvedLocation location)
        {
            if(!location.is_register())
            {
                fatal("AArch64 emitter requires a register-mapped F64 value");
            }
            PhysicalRegister reg = location.reg();
            if(reg.register_class() != RegisterClass::SIMD)
            {
                fatal("AArch64 emitter requires a SIMD-mapped F64 value");
            }
            return DRegister(reg.number());
        }

        // Only direct loads and stores need an encodable displacement.
        // Transition programs access their stack operands through C++.
        bool stack_access_fits(Instruction instruction,
                               const EffectiveAssignments &assignments)
        {
            auto fits = [](StackOffset offset) {
                return aarch64_detail::try_encode_load_store_address(
                           AArch64FramePointerRegister, offset.byte_offset(),
                           sizeof(Value))
                    .has_value();
            };
            auto input_fits = [&](size_t index) {
                ResolvedLocation source = assignments.input(instruction, index);
                return source.is_register() || fits(source.stack());
            };
            switch(instruction.kind())
            {
                case InstructionKind::RegisterLoadStack:
                    return fits(instruction.as<RegisterLoadStackInstruction>()
                                    .source());
                case InstructionKind::RegisterStoreStack:
                    return fits(instruction.as<RegisterStoreStackInstruction>()
                                    .destination());
                case InstructionKind::BoxF64:
                    return input_fits(BoxF64Instruction::source_operand_index);
                case InstructionKind::Return:
                    return input_fits(ReturnInstruction::
                                          previous_frame_pointer_operand_index);
                default:
                    return true;
            }
        }

        MachineAddress trusted_handler_address(TrustedHandlerTarget handler)
        {
            assert(handler != nullptr);
            return cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(handler));
        }

        void emit_native_exception_check(AArch64MacroAssembler &assembler,
                                         Label resume)
        {
            const Label success = assembler.emitter().make_label();
            assembler.cmp(XRegister(0), value_exception);
            assembler.b(AArch64Condition::NotEqual, success);
            // The native callee can clobber LR. Recover the exact continuation
            // for exception lookup and the runtime entry's frame record.
            assembler.adr(AArch64InterpreterPcRegister, resume);
            assembler.mov(XRegister(30), AArch64InterpreterPcRegister);
            assembler.mov(XRegister(21), AArch64FramePointerRegister);
            assembler.b(cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&cl_propagate_jit_exception)));
            assembler.emitter().resolve(success);
        }

        void emit_smi_divmod(
            AArch64MacroAssembler &a, const EffectiveAssignments &assignments,
            BinaryArithmeticSMIWithSideExitInstruction operation, Label exit)
        {
            const bool floor_div =
                operation.subkind() ==
                BinaryArithmeticSMIWithSideExitSubkind::FloorDivSMIWithSideExit;
            XRegister lhs =
                gpr(assignments.input(operation, operation.lhs_operand_index));
            XRegister rhs =
                gpr(assignments.input(operation, operation.rhs_operand_index));
            XRegister result = gpr(assignments.result(operation.id()));
            constexpr XRegister quotient = Scratch0;
            constexpr XRegister remainder = Scratch1;

            // The scale cancels in the quotient. MSUB then produces a
            // tagged remainder. Keep both inputs intact until the last use.
            a.cbz(rhs, exit);
            a.emit_divide(DivideOp::Sdiv, quotient, lhs, rhs);
            if(floor_div)
            {
                // Only SMI_MIN // -1 exceeds the SMI range.
                a.mov(Scratch1, static_cast<uint64_t>(-value_smi_min));
                a.cmp(quotient, Scratch1);
                a.b(AArch64Condition::Equal, exit);
            }
            a.emit_multiply_accumulate(MultiplyAccumulateOp::Msub, remainder,
                                       quotient, rhs, lhs);

            // Reuse the discarded half of divmod. Its sign bit selects
            // correction only for a nonzero remainder opposite in sign to rhs.
            XRegister correction = floor_div ? remainder : quotient;
            a.cmp(remainder, 0);
            a.emit_logical_reg(LogicalOp::Eor, correction, remainder, rhs);
            a.emit_conditional_select(AArch64Condition::Equal, correction, xzr,
                                      correction);
            if(floor_div)
            {
                a.emit_arithmetic_reg(ArithmeticOp::Add, quotient, quotient,
                                      correction, ArithmeticShift::Asr, 63);
                a.emit_logical_reg(LogicalOp::Orr, result, xzr, quotient,
                                   InvertMode::Normal, LogicalShift::Lsl,
                                   value_tag_bits);
            }
            else
            {
                a.emit_logical_reg(LogicalOp::And, correction, rhs, correction,
                                   InvertMode::Normal, LogicalShift::Asr, 63);
                a.emit_arithmetic_reg(ArithmeticOp::Add, result, remainder,
                                      correction);
            }
        }

        void emit_binary_logical_smi(AArch64MacroAssembler &assembler,
                                     const EffectiveAssignments &assignments,
                                     BinaryLogicalSMIInstruction logical)
        {
            LogicalOp operation = [&] {
                switch(logical.subkind())
                {
                    case BinaryLogicalSMISubkind::AndSMI:
                        return LogicalOp::And;
                    case BinaryLogicalSMISubkind::OrrSMI:
                        return LogicalOp::Orr;
                    case BinaryLogicalSMISubkind::EorSMI:
                        return LogicalOp::Eor;
                }
                __builtin_unreachable();
            }();
            assembler.emit_logical_reg(
                operation, gpr(assignments.result(logical.id())),
                gpr(assignments.input(logical, logical.lhs_operand_index)),
                gpr(assignments.input(logical, logical.rhs_operand_index)));
        }

        void emit_unary_arithmetic_f64(AArch64MacroAssembler &assembler,
                                       const EffectiveAssignments &assignments,
                                       UnaryArithmeticF64Instruction arithmetic)
        {
            FPUnaryOp operation = [&] {
                switch(arithmetic.subkind())
                {
                    case UnaryArithmeticF64Subkind::NegF64:
                        return FPUnaryOp::Neg;
                }
                __builtin_unreachable();
            }();
            assembler.emit_fp_unary(
                operation, f64(assignments.result(arithmetic.id())),
                f64(assignments.input(arithmetic,
                                      arithmetic.source_operand_index)));
        }

        void
        emit_binary_arithmetic_f64(AArch64MacroAssembler &assembler,
                                   const EffectiveAssignments &assignments,
                                   BinaryArithmeticF64Instruction arithmetic)
        {
            FPBinaryOp operation = [&] {
                switch(arithmetic.subkind())
                {
                    case BinaryArithmeticF64Subkind::AddF64:
                        return FPBinaryOp::Add;
                    case BinaryArithmeticF64Subkind::SubF64:
                        return FPBinaryOp::Sub;
                    case BinaryArithmeticF64Subkind::MulF64:
                        return FPBinaryOp::Mul;
                    case BinaryArithmeticF64Subkind::DivF64:
                        return FPBinaryOp::Div;
                }
                __builtin_unreachable();
            }();
            assembler.emit_fp_binary(
                operation, f64(assignments.result(arithmetic.id())),
                f64(assignments.input(arithmetic,
                                      arithmetic.lhs_operand_index)),
                f64(assignments.input(arithmetic,
                                      arithmetic.rhs_operand_index)));
        }

        AArch64Condition
        emit_is_comparison(AArch64MacroAssembler &assembler,
                           const EffectiveAssignments &assignments,
                           IsComparisonInstruction comparison)
        {
            assembler.cmp(gpr(assignments.input(comparison,
                                                comparison.lhs_operand_index)),
                          gpr(assignments.input(comparison,
                                                comparison.rhs_operand_index)));
            switch(comparison.subkind())
            {
                case IsComparisonSubkind::Is:
                    return AArch64Condition::Equal;
                case IsComparisonSubkind::IsNot:
                    return AArch64Condition::NotEqual;
            }
            __builtin_unreachable();
        }

        AArch64Condition
        emit_binary_comparison_smi(AArch64MacroAssembler &assembler,
                                   const EffectiveAssignments &assignments,
                                   BinaryComparisonSMIInstruction comparison)
        {
            assembler.cmp(gpr(assignments.input(comparison,
                                                comparison.lhs_operand_index)),
                          gpr(assignments.input(comparison,
                                                comparison.rhs_operand_index)));
            switch(comparison.subkind())
            {
                case BinaryComparisonSMISubkind::EqualSMI:
                    return AArch64Condition::Equal;
                case BinaryComparisonSMISubkind::NotEqualSMI:
                    return AArch64Condition::NotEqual;
                case BinaryComparisonSMISubkind::LessSMI:
                    return AArch64Condition::SignedLess;
                case BinaryComparisonSMISubkind::LessEqualSMI:
                    return AArch64Condition::SignedLessOrEqual;
                case BinaryComparisonSMISubkind::GreaterSMI:
                    return AArch64Condition::SignedGreater;
                case BinaryComparisonSMISubkind::GreaterEqualSMI:
                    return AArch64Condition::SignedGreaterOrEqual;
            }
            __builtin_unreachable();
        }

        AArch64Condition
        emit_binary_comparison_f64(AArch64MacroAssembler &assembler,
                                   const EffectiveAssignments &assignments,
                                   BinaryComparisonF64Instruction comparison)
        {
            assembler.emit_fp_compare(
                f64(assignments.input(comparison,
                                      comparison.lhs_operand_index)),
                f64(assignments.input(comparison,
                                      comparison.rhs_operand_index)));
            switch(comparison.subkind())
            {
                case BinaryComparisonF64Subkind::EqualF64:
                    return AArch64Condition::Equal;
                case BinaryComparisonF64Subkind::NotEqualF64:
                    return AArch64Condition::NotEqual;
                case BinaryComparisonF64Subkind::LessF64:
                    return AArch64Condition::Negative;
                case BinaryComparisonF64Subkind::LessEqualF64:
                    return AArch64Condition::UnsignedLowerOrSame;
                case BinaryComparisonF64Subkind::GreaterF64:
                    return AArch64Condition::SignedGreater;
                case BinaryComparisonF64Subkind::GreaterEqualF64:
                    return AArch64Condition::SignedGreaterOrEqual;
            }
            __builtin_unreachable();
        }

        void
        emit_tagged_boolean_from_flags(AArch64MacroAssembler &assembler,
                                       const EffectiveAssignments &assignments,
                                       AArch64Condition true_condition,
                                       Instruction instruction)
        {
            XRegister result = gpr(assignments.result(instruction.id()));
            XRegister temporary =
                gpr(assignments.temporary(instruction.id(), 0));
            assembler.mov(result,
                          static_cast<uint64_t>(Value::False().as.integer));
            assembler.mov(temporary,
                          static_cast<uint64_t>(Value::True().as.integer));
            assembler.emit_conditional_select(true_condition, result, temporary,
                                              result);
        }

        void emit_tagged_value_mask_test(AArch64MacroAssembler &assembler,
                                         XRegister source, uint8_t mask,
                                         XRegister scratch)
        {
            if(aarch64_detail::try_logical_immediate_64(mask).has_value())
            {
                assembler.tst(source, mask);
                return;
            }
            assembler.mov(scratch, mask);
            assembler.tst(source, scratch);
        }

        AArch64Condition emit_tagged_value_class_check(
            AArch64MacroAssembler &assembler, XRegister source,
            TaggedValueClass expected_class, XRegister scratch)
        {
            switch(expected_class.kind())
            {
                case TaggedValueClassKind::MaskedEqual:
                    if(expected_class.expected() == 0)
                    {
                        emit_tagged_value_mask_test(
                            assembler, source, expected_class.mask(), scratch);
                    }
                    else
                    {
                        if(aarch64_detail::try_logical_immediate_64(
                               expected_class.mask())
                               .has_value())
                        {
                            assembler.emit_logical_imm(LogicalOp::And, scratch,
                                                       source,
                                                       expected_class.mask());
                        }
                        else
                        {
                            assembler.mov(scratch, expected_class.mask());
                            assembler.emit_logical_reg(LogicalOp::And, scratch,
                                                       source, scratch);
                        }
                        assembler.cmp(scratch, expected_class.expected());
                    }
                    return AArch64Condition::Equal;
                case TaggedValueClassKind::MaskedNonZero:
                    emit_tagged_value_mask_test(assembler, source,
                                                expected_class.mask(), scratch);
                    return AArch64Condition::NotEqual;
            }
            __builtin_unreachable();
        }

        AArch64Condition
        emit_combined_tagged_value_class_check(AArch64MacroAssembler &assembler,
                                               XRegister lhs, XRegister rhs,
                                               TaggedValueClass expected_class)
        {
            assert(expected_class.kind() == TaggedValueClassKind::MaskedEqual);
            if(lhs.encoding() == rhs.encoding())
            {
                return emit_tagged_value_class_check(assembler, lhs,
                                                     expected_class, Scratch0);
            }

            if(expected_class.expected() == 0)
            {
                assembler.emit_logical_reg(LogicalOp::Orr, Scratch0, lhs, rhs);
            }
            else if(aarch64_detail::try_logical_immediate_64(
                        expected_class.expected())
                        .has_value())
            {
                assembler.emit_logical_imm(LogicalOp::Eor, Scratch0, lhs,
                                           expected_class.expected());
                assembler.emit_logical_imm(LogicalOp::Eor, Scratch1, rhs,
                                           expected_class.expected());
                assembler.emit_logical_reg(LogicalOp::Orr, Scratch0, Scratch0,
                                           Scratch1);
            }
            else
            {
                assembler.mov(Scratch0, expected_class.expected());
                assembler.emit_logical_reg(LogicalOp::Eor, Scratch1, lhs,
                                           Scratch0);
                assembler.emit_logical_reg(LogicalOp::Eor, Scratch0, rhs,
                                           Scratch0);
                assembler.emit_logical_reg(LogicalOp::Orr, Scratch0, Scratch1,
                                           Scratch0);
            }
            emit_tagged_value_mask_test(assembler, Scratch0,
                                        expected_class.mask(), Scratch1);
            return AArch64Condition::Equal;
        }

        void emit_branch_from_flags(AArch64MacroAssembler &assembler,
                                    AArch64Condition true_condition,
                                    const Block *true_target,
                                    const Block *false_target,
                                    const Block *next_block,
                                    const BlockLabels &block_labels)
        {
            if(true_target == false_target)
            {
                if(true_target != next_block)
                {
                    assembler.b(block_label(block_labels, true_target));
                }
                return;
            }
            if(true_target == next_block)
            {
                assembler.b(invert_condition(true_condition),
                            block_label(block_labels, false_target));
                return;
            }
            assembler.b(true_condition, block_label(block_labels, true_target));
            if(false_target != next_block)
            {
                assembler.b(block_label(block_labels, false_target));
            }
        }

        bool edge_uses_value(const BlockEdge &edge, InstructionId value)
        {
            for(ProgramValueRef argument: edge.arguments())
            {
                if(argument.instruction_id() == value)
                {
                    return true;
                }
            }
            return false;
        }

        bool branch_edges_use_value(ConditionalBranchInstruction branch,
                                    InstructionId value)
        {
            return edge_uses_value(*branch.true_edge(), value) ||
                   edge_uses_value(*branch.false_edge(), value);
        }
    }  // namespace

    static int32_t recovery_delta(const ControlFlowGraph &graph)
    {
        const auto &order = graph.bytecode_state_order();
        return order ? aarch64_recovery_delta_slots(order->n_parameters()) : 0;
    }

    enum class FrameKind
    {
        Frameless,
        Framed
    };

    static void reserve_stack_slots(AArch64MacroAssembler &assembler,
                                    uint32_t slots)
    {
        uint32_t bytes = slots * sizeof(Value);
        if(bytes >> 12)
            assembler.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp,
                                            bytes >> 12,
                                            AddImmediateShift::Twelve);
        if(bytes & 4095)
            assembler.emit_arithmetic_imm12(ArithmeticOp::Sub, xsp, xsp,
                                            bytes & 4095);
    }

    static void emit_write_barrier(AArch64MacroAssembler &a,
                                   Instruction barrier,
                                   const EffectiveAssignments &assignments,
                                   MachineAddress remember)
    {
        static_assert(value_collectible_ptr_tag == (1u << 4));
        static_assert(
            static_cast<uint8_t>(HeapGenerationState::Young) == 1 &&
            static_cast<uint8_t>(HeapGenerationState::Old) == 2 &&
            static_cast<uint8_t>(HeapGenerationState::OldRemembered) == 3);
        constexpr WRegister generation(Scratch0.encoding());
        const Label done = a.emitter().make_label();
        static_assert(WriteBarrierInstruction::owner_operand_index ==
                      WriteBarrierOwnerOnlyInstruction::owner_operand_index);
        const XRegister owner = gpr(assignments.input(
            barrier, WriteBarrierInstruction::owner_operand_index));
        auto check_owner = [&] {
            a.ldrb(generation, owner, HeapHeader::generation_offset());
            a.tbnz(Scratch0, 0, done);  // Young or already remembered.
        };
        auto check_child = [&] {
            const XRegister child = gpr(assignments.input(
                barrier, WriteBarrierInstruction::child_operand_index));
            a.tbz(child, 4, done);  // Only collectible pointers can be young.
            a.ldrb(generation, child, HeapHeader::generation_offset());
            a.tbnz(Scratch0, 1, done);
        };
        if(barrier.kind() == InstructionKind::WriteBarrierChildFirst)
            check_child();
        check_owner();
        if(barrier.kind() == InstructionKind::WriteBarrierOwnerFirst)
            check_child();
        a.mov(Scratch1, owner);
        a.bl(remember, Scratch0);
        a.emitter().resolve(done);
    }

    static void prepare_slot_address(AArch64MacroAssembler &assembler,
                                     XRegister &base, int64_t &offset)
    {
        if(!aarch64_detail::try_encode_load_store_address(base, offset,
                                                          sizeof(Value)))
        {
            assembler.mov(Scratch0, static_cast<uint64_t>(offset));
            assembler.emit_arithmetic_reg(ArithmeticOp::Add, Scratch0, base,
                                          Scratch0);
            base = Scratch0;
            offset = 0;
        }
    }

    static ReferenceMapBindings generate_assembly(
        const ControlFlowGraph &graph, const EffectiveAssignments &assignments,
        const SideExitBindings &bindings, AArch64MacroAssembler &assembler,
        AArch64RuntimeTargets targets, FrameKind frame)
    {
        ReferenceMapBindings reference_maps;
        const auto &order = graph.bytecode_state_order();
        const uint32_t frame_slots =
            assignments.frame_layout().frame_size_in_slots();
        if(frame == FrameKind::Framed)
        {
            assembler.push_frame_record();
            reserve_stack_slots(assembler, frame_slots);
        }
        const std::vector<const Block *> layout =
            ordered_blocks(graph, BlockOrder::Forward);
        const Block *entry = graph.normal_entry_block();
        assert(entry != nullptr);
        assert(layout.front() == entry);
        assert(entry->predecessor_edges().empty());
        (void)entry;

        BlockLabels block_labels;
        block_labels.reserve(layout.size());
        for(const Block *block: layout)
        {
            bool inserted =
                block_labels.emplace(block, assembler.emitter().make_label())
                    .second;
            assert(inserted);
            (void)inserted;
        }

        std::span<const SideExitBinding> exits = bindings.bindings();
        std::vector<Label> side_exit_labels;
        side_exit_labels.reserve(exits.size());
        for(size_t i = 0; i < exits.size(); ++i)
        {
            side_exit_labels.push_back(assembler.emitter().make_label());
        }
        auto side_exit_target = [&](Instruction owner) {
            SideExitBindingId id = bindings.binding_for(owner.id());
            return side_exit_labels[id.value()];
        };

        auto emit_single_instruction = [&](Instruction instruction,
                                           const Block *next_block) {
            switch(CL_JIT_MACHINE_INSTRUCTION_MATCH(instruction))
            {
                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(NotPresent)
                {
                    // Side exits recover unavailable values too. Define a
                    // valid sentinel rather than expose stale register bits.
                    assembler.mov(
                        gpr(assignments.result(instruction.id())),
                        static_cast<uint64_t>(Value::not_present().as.integer));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(Const, constant_instruction)
                {
                    Value constant = constant_instruction.constant();
                    XRegister destination =
                        gpr(assignments.result(instruction.id()));
                    if(constant.is_inline())
                    {
                        assembler.mov(destination, static_cast<uint64_t>(
                                                       constant.as.integer));
                    }
                    else
                    {
                        assembler.ldr(destination, constant);
                    }
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(ConstF64, constant_instruction)
                {
                    uint64_t bits = constant_instruction.bits();
                    DRegister destination =
                        f64(assignments.result(constant_instruction.id()));
                    if(bits == 0)
                    {
                        assembler.emit_movi_64bit_mask(destination, 0);
                        break;
                    }
                    if(std::optional<uint8_t> immediate =
                           aarch64_detail::try_encode_f64_immediate(bits))
                    {
                        assembler.emit_fmov_immediate(destination, *immediate);
                        break;
                    }
                    ConstantPoolEntry entry =
                        assembler.emitter().add_data_to_constant_pool(
                            std::as_bytes(std::span(&bits, 1)));
                    assembler.adr(Scratch0, entry);
                    assembler.ldr(destination, Scratch0, 0);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(LoadTaggedValue, load)
                {
                    XRegister base =
                        gpr(assignments.input(load, load.base_operand_index));
                    XRegister result = gpr(assignments.result(load.id()));
                    int64_t offset = load.byte_offset();
                    prepare_slot_address(assembler, base, offset);
                    assembler.ldr(result, base, offset);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(WriteBarrierChildFirst)
                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(WriteBarrierOwnerFirst)
                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(WriteBarrierOwnerOnly)
                emit_write_barrier(assembler, instruction, assignments,
                                   targets.stubs.remember);
                break;

                CL_JIT_MACHINE_INSTRUCTION_CASE(StoreTaggedValue, store)
                {
                    XRegister base =
                        gpr(assignments.input(store, store.base_operand_index));
                    XRegister value = gpr(
                        assignments.input(store, store.value_operand_index));
                    int64_t offset = store.byte_offset();
                    prepare_slot_address(assembler, base, offset);
                    assembler.str(value, base, offset);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(UnboxF64, unbox_instruction)
                {
                    assembler.ldr(
                        f64(assignments.result(unbox_instruction.id())),
                        gpr(assignments.input(
                            unbox_instruction,
                            unbox_instruction.source_operand_index)),
                        Float::value_offset());
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(BinaryLogicalSMI,
                                                       logical_instruction)
                {
                    emit_binary_logical_smi(assembler, assignments,
                                            logical_instruction);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(UnaryArithmeticF64,
                                                       arithmetic_instruction)
                {
                    emit_unary_arithmetic_f64(assembler, assignments,
                                              arithmetic_instruction);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(BinaryArithmeticF64,
                                                       arithmetic_instruction)
                {
                    emit_binary_arithmetic_f64(assembler, assignments,
                                               arithmetic_instruction);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(InlineTruthiness,
                                                       conversion)
                {
                    XRegister source = gpr(assignments.input(
                        conversion, conversion.source_operand_index));
                    assembler.tst(source, value_truthy_mask);
                    AArch64Condition condition =
                        conversion.subkind() ==
                                InlineTruthinessSubkind::InlineTruthy
                            ? AArch64Condition::NotEqual
                            : AArch64Condition::Equal;
                    emit_tagged_boolean_from_flags(assembler, assignments,
                                                   condition, instruction);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(IsComparison, comparison)
                {
                    AArch64Condition true_condition =
                        emit_is_comparison(assembler, assignments, comparison);
                    emit_tagged_boolean_from_flags(assembler, assignments,
                                                   true_condition, instruction);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(BinaryComparisonSMI,
                                                       comparison)
                {
                    AArch64Condition true_condition =
                        emit_binary_comparison_smi(assembler, assignments,
                                                   comparison);
                    emit_tagged_boolean_from_flags(assembler, assignments,
                                                   true_condition, instruction);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(BinaryComparisonF64,
                                                       comparison)
                {
                    AArch64Condition true_condition =
                        emit_binary_comparison_f64(assembler, assignments,
                                                   comparison);
                    emit_tagged_boolean_from_flags(assembler, assignments,
                                                   true_condition, instruction);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(RegisterMove, move)
                {
                    const PhysicalRegister dst = move.destination();
                    const PhysicalRegister src = move.source();
                    assert(dst.register_class() == src.register_class());
                    switch(dst.register_class())
                    {
                        case RegisterClass::GPR:
                            assembler.mov(XRegister(dst.number()),
                                          XRegister(src.number()));
                            return;
                        case RegisterClass::SIMD:
                            assembler.emit_fp_unary(FPUnaryOp::Mov,
                                                    DRegister(dst.number()),
                                                    DRegister(src.number()));
                            return;
                        case RegisterClass::Count:
                            break;
                    }
                    fatal("invalid AArch64 move register class");
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(RegisterLoadStack, load)
                {
                    const PhysicalRegister dst = load.destination();
                    const int64_t offset = load.source().byte_offset();
                    switch(dst.register_class())
                    {
                        case RegisterClass::GPR:
                            assembler.ldr(XRegister(dst.number()),
                                          AArch64FramePointerRegister, offset);
                            return;
                        case RegisterClass::SIMD:
                            assembler.ldr(DRegister(dst.number()),
                                          AArch64FramePointerRegister, offset);
                            return;
                        case RegisterClass::Count:
                            break;
                    }
                    fatal("invalid AArch64 load register class");
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(RegisterStoreStack, store)
                {
                    const PhysicalRegister src = store.source();
                    const int64_t offset = store.destination().byte_offset();
                    switch(src.register_class())
                    {
                        case RegisterClass::GPR:
                            assembler.str(XRegister(src.number()),
                                          AArch64FramePointerRegister, offset);
                            return;
                        case RegisterClass::SIMD:
                            assembler.str(DRegister(src.number()),
                                          AArch64FramePointerRegister, offset);
                            return;
                        case RegisterClass::Count:
                            break;
                    }
                    fatal("invalid AArch64 store register class");
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(Mov, move_instruction)
                {
                    assembler.mov(gpr(assignments.result(instruction.id())),
                                  gpr(assignments.input(
                                      move_instruction,
                                      move_instruction.source_operand_index)));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(MovF64, move_instruction)
                {
                    assembler.emit_fp_unary(
                        FPUnaryOp::Mov,
                        f64(assignments.result(move_instruction.id())),
                        f64(assignments.input(
                            move_instruction,
                            move_instruction.source_operand_index)));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(MovPointer,
                                                move_pointer_instruction)
                {
                    assembler.mov(
                        gpr(assignments.result(instruction.id())),
                        gpr(assignments.input(
                            move_pointer_instruction,
                            move_pointer_instruction.source_operand_index)));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(NoSafepointCall)
                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(NativeCallWithRefMap)
                {
                    assert(
                        gpr(assignments.result(instruction.id())).encoding() ==
                        0);
                    for(uint32_t index = 0; index < instruction.operand_count();
                        ++index)
                        assert(gpr(assignments.input(instruction, index))
                                   .encoding() == index + 1);
                    const bool needs_map = instruction.has_reference_map();
                    const NativeCallTarget target =
                        needs_map
                            ? instruction.as<NativeCallWithRefMapInstruction>()
                                  .target()
                            : instruction.as<NoSafepointCallInstruction>()
                                  .target();
                    assembler.mov(XRegister(0), AArch64ThreadStateRegister);
                    assembler.bl(trusted_handler_address(target.function));
                    const bool may_raise = has_trusted_handler_effects(
                        target.effects, TrustedHandlerEffects::MayRaise);
                    if(!needs_map && !may_raise)
                        break;
                    const Label resume = assembler.emitter().make_label();
                    if(needs_map)
                        reference_maps.bind(assembler, resume,
                                            instruction.reference_map_id());
                    else
                        assembler.emitter().resolve(resume);
                    if(may_raise)
                        emit_native_exception_check(assembler, resume);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(
                    DirectManagedCallWithRefMap)
                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(
                    IndirectManagedCallWithRefMap)
                {
                    const Label resume = assembler.emitter().make_label();
                    if(instruction.kind() ==
                       InstructionKind::DirectManagedCallWithRefMap)
                    {
                        JitCodeObject *target =
                            instruction
                                .as<DirectManagedCallWithRefMapInstruction>()
                                .compiled_target();
                        // The embedded address depends on this exact version,
                        // even after the callee installs a replacement.
                        assembler.emitter().add_heap_object_to_constant_pool(
                            target);
                        assembler.bl(target->entry());
                    }
                    else
                    {
                        auto call =
                            instruction
                                .as<IndirectManagedCallWithRefMapInstruction>();
                        XRegister function = gpr(assignments.input(
                            call, call.function_operand_index));
                        assembler.ldr(Scratch0, function,
                                      CL_FUNCTION_CODE_OBJECT);
                        assembler.ldr(Scratch0, Scratch0,
                                      CL_CODE_JIT_CALL_ENTRY);
                        assembler.emit_blr(Scratch0);
                    }
                    reference_maps.bind(assembler, resume,
                                        instruction.reference_map_id());
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(PollWithRefMap, poll)
                {
                    const Label resume = assembler.emitter().make_label();
                    constexpr WRegister pending(Scratch0.encoding());
                    assembler.load_page_address(Scratch0,
                                                targets.safepoint_pending);
                    assembler.ldrb(pending, Scratch0,
                                   targets.safepoint_pending.offset_within(12));
                    assembler.cbz(pending, resume);
                    assembler.bl(targets.stubs.poll);
                    // The fast path rejoins at the exact LR saved by the stub.
                    reference_maps.bind(assembler, resume,
                                        poll.reference_map_id());
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(BoxF64, box_instruction)
                {
                    ResolvedLocation source = assignments.input(
                        box_instruction, box_instruction.source_operand_index);
                    if(source.is_register())
                    {
                        DRegister fp_source = f64(source);
                        if(fp_source.encoding() != 0)
                        {
                            assembler.emit_fp_unary(FPUnaryOp::Mov,
                                                    DRegister(0), fp_source);
                        }
                    }
                    else
                    {
                        assembler.ldr(DRegister(0), AArch64FramePointerRegister,
                                      source.stack().byte_offset());
                    }
                    assert(gpr(assignments.result(box_instruction.id()))
                               .encoding() == 0);
                    assembler.bl(targets.stubs.box_f64);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(AddSMIWithSideExit,
                                                add_instruction)
                {
                    assembler.emit_arithmetic_reg(
                        ArithmeticOp::Adds,
                        gpr(assignments.result(instruction.id())),
                        gpr(assignments.input(
                            add_instruction,
                            add_instruction.lhs_operand_index)),
                        gpr(assignments.input(
                            add_instruction,
                            add_instruction.rhs_operand_index)));
                    assembler.b(AArch64Condition::Overflow,
                                side_exit_target(add_instruction));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(SubSMIWithSideExit,
                                                sub_instruction)
                {
                    assembler.emit_arithmetic_reg(
                        ArithmeticOp::Subs,
                        gpr(assignments.result(instruction.id())),
                        gpr(assignments.input(
                            sub_instruction,
                            sub_instruction.lhs_operand_index)),
                        gpr(assignments.input(
                            sub_instruction,
                            sub_instruction.rhs_operand_index)));
                    assembler.b(AArch64Condition::Overflow,
                                side_exit_target(sub_instruction));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(MulSMIWithSideExit,
                                                mul_instruction)
                {
                    XRegister result =
                        gpr(assignments.result(mul_instruction.id()));
                    XRegister lhs = gpr(assignments.input(
                        mul_instruction, mul_instruction.lhs_operand_index));
                    XRegister temporary =
                        gpr(assignments.temporary(mul_instruction.id(), 0));

                    assembler.asr(temporary,
                                  gpr(assignments.input(
                                      mul_instruction,
                                      mul_instruction.rhs_operand_index)),
                                  5);
                    assembler.mul(result, lhs, temporary);
                    assembler.smulh(temporary, lhs, temporary);
                    assembler.emit_arithmetic_reg(ArithmeticOp::Subs, xzr,
                                                  temporary, result,
                                                  ArithmeticShift::Asr, 63);
                    assembler.b(AArch64Condition::NotEqual,
                                side_exit_target(mul_instruction));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(RShiftSMIWithSideExit, shift)
                {
                    XRegister lhs =
                        gpr(assignments.input(shift, shift.lhs_operand_index));
                    XRegister rhs =
                        gpr(assignments.input(shift, shift.rhs_operand_index));
                    XRegister result = gpr(assignments.result(shift.id()));
                    assembler.asr(Scratch0, rhs, value_tag_bits);
                    // ASRV masks the count. Exit for negative counts and counts
                    // >= 64.
                    assembler.cmp(Scratch0, 63);
                    assembler.b(AArch64Condition::UnsignedHigher,
                                side_exit_target(shift));
                    assembler.emit_variable_shift(VariableShiftOp::Asrv, result,
                                                  lhs, Scratch0);
                    assembler.emit_logical_imm(LogicalOp::And, result, result,
                                               ~value_tag_mask);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(LShiftSMIWithSideExit, shift)
                {
                    XRegister lhs =
                        gpr(assignments.input(shift, shift.lhs_operand_index));
                    XRegister rhs =
                        gpr(assignments.input(shift, shift.rhs_operand_index));
                    assembler.asr(Scratch0, rhs, value_tag_bits);
                    // The tagged value already occupies the full register.
                    // An unsigned comparison also rejects negative counts.
                    assembler.emit_count_leading_sign_bits(Scratch1, lhs);
                    assembler.cmp(Scratch0, Scratch1);
                    assembler.b(AArch64Condition::UnsignedHigher,
                                side_exit_target(shift));
                    assembler.emit_variable_shift(
                        VariableShiftOp::Lslv,
                        gpr(assignments.result(shift.id())), lhs, Scratch0);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(FloorDivSMIWithSideExit,
                                                division)
                {
                    emit_smi_divmod(assembler, assignments, division,
                                    side_exit_target(division));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(ModSMIWithSideExit, modulo)
                {
                    emit_smi_divmod(assembler, assignments, modulo,
                                    side_exit_target(modulo));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(ShapeGuardWithSideExit,
                                                       guard_instruction)
                {
                    XRegister input = gpr(assignments.input(
                        guard_instruction,
                        guard_instruction.object_operand_index));
                    Label target = side_exit_target(guard_instruction);
                    switch(guard_instruction.subkind())
                    {
                        case ShapeGuardWithSideExitSubkind::
                            PointerAndShapeGuardWithSideExit:
                            assembler.tst(input, value_ptr_mask);
                            assembler.b(AArch64Condition::Equal, target);
                            break;
                        case ShapeGuardWithSideExitSubkind::
                            ShapeOnlyGuardWithSideExit:
                            break;
                    }
                    assembler.ldr(XRegister(16), input,
                                  CL_OFFSETOF(Object, shape));
                    assembler.ldr(XRegister(17),
                                  guard_instruction.expected_shape());
                    assembler.cmp(XRegister(16), XRegister(17));
                    assembler.b(AArch64Condition::NotEqual, target);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(NonNegativeGuardWithSideExit,
                                                guard)
                {
                    assembler.tbnz(gpr(assignments.input(
                                       guard, guard.value_operand_index)),
                                   63, side_exit_target(guard));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(CheckNotImplementedWithSideExit,
                                                check)
                {
                    assembler.cmp(gpr(assignments.input(
                                      check, check.call_result_operand_index)),
                                  value_not_implemented);
                    assembler.b(AArch64Condition::Equal,
                                side_exit_target(check));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(ValueGuardWithSideExit, guard)
                {
                    assembler.cmp(gpr(assignments.input(
                                      guard, guard.actual_operand_index)),
                                  gpr(assignments.input(
                                      guard, guard.expected_operand_index)));
                    assembler.b(AArch64Condition::NotEqual,
                                side_exit_target(guard));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(ValidityCellGuardWithSideExit,
                                                guard_instruction)
                {
                    assembler.ldr(XRegister(16), guard_instruction.validity());
                    assembler.ldr(WRegister(16), XRegister(16),
                                  ValidityCell::valid_offset());
                    assembler.tst(XRegister(16), 1);
                    assembler.b(AArch64Condition::Equal,
                                side_exit_target(guard_instruction));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(InlineTagGuardWithSideExit,
                                                guard_instruction)
                {
                    XRegister input = gpr(assignments.input(
                        guard_instruction,
                        guard_instruction.value_operand_index));
                    AArch64Condition success_condition =
                        emit_tagged_value_class_check(
                            assembler, input,
                            guard_instruction.expected_class(), XRegister(16));
                    Label target = side_exit_target(guard_instruction);
                    assembler.b(invert_condition(success_condition), target);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(ConditionalBranch,
                                                branch_instruction)
                {
                    const Block *true_target =
                        branch_instruction.true_edge()->target();
                    const Block *false_target =
                        branch_instruction.false_edge()->target();
                    if(true_target != false_target)
                    {
                        XRegister condition = gpr(assignments.input(
                            branch_instruction,
                            branch_instruction.condition_operand_index));
                        assembler.tst(condition, value_truthy_mask);
                    }
                    emit_branch_from_flags(
                        assembler, AArch64Condition::NotEqual, true_target,
                        false_target, next_block, block_labels);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(UnconditionalBranch,
                                                branch_instruction)
                {
                    const Block *target = branch_instruction.edge()->target();
                    if(target != next_block)
                    {
                        assembler.b(block_label(block_labels, target));
                    }
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(ResumeInInterpreterWithSideExit,
                                                resume_instruction)
                {
                    assembler.b(side_exit_target(resume_instruction));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(Return)
                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(BareReturn)
                {
                    static_assert(
                        ReturnInstruction::return_value_operand_index ==
                        BareReturnInstruction::return_value_operand_index);
                    assert(
                        gpr(assignments.input(
                                instruction,
                                ReturnInstruction::return_value_operand_index))
                            .encoding() == 0);
                    if(frame == FrameKind::Framed)
                        assembler.pop_frame_record();
                    assembler.emit_ret();
                    break;
                }

                default:
                    assert(false);
            }
        };

        auto emit_instruction = [&](Instruction instruction,
                                    std::optional<Instruction> next_instruction,
                                    const Block *next_block) {
            if(next_instruction.has_value() &&
               next_instruction->kind() == InstructionKind::ConditionalBranch)
            {
                ConditionalBranchInstruction branch =
                    next_instruction->as<ConditionalBranchInstruction>();
                if(branch.condition().instruction_id() == instruction.id())
                {
                    std::optional<AArch64Condition> true_condition;
                    if(IsComparisonInstruction::accepts_kind(
                           instruction.kind()))
                    {
                        IsComparisonInstruction comparison =
                            instruction.as<IsComparisonInstruction>();
                        true_condition = emit_is_comparison(
                            assembler, assignments, comparison);
                    }
                    else if(BinaryComparisonSMIInstruction::accepts_kind(
                                instruction.kind()))
                    {
                        BinaryComparisonSMIInstruction comparison =
                            instruction.as<BinaryComparisonSMIInstruction>();
                        true_condition = emit_binary_comparison_smi(
                            assembler, assignments, comparison);
                    }
                    else if(BinaryComparisonF64Instruction::accepts_kind(
                                instruction.kind()))
                    {
                        BinaryComparisonF64Instruction comparison =
                            instruction.as<BinaryComparisonF64Instruction>();
                        true_condition = emit_binary_comparison_f64(
                            assembler, assignments, comparison);
                    }

                    if(true_condition.has_value())
                    {
                        if(branch_edges_use_value(branch, instruction.id()))
                        {
                            emit_tagged_boolean_from_flags(
                                assembler, assignments, *true_condition,
                                instruction);
                        }
                        emit_branch_from_flags(assembler, *true_condition,
                                               branch.true_edge()->target(),
                                               branch.false_edge()->target(),
                                               next_block, block_labels);
                        return ConsumedInstructionCount::Two;
                    }
                }
            }

            if(instruction.kind() ==
                   InstructionKind::InlineTagGuardWithSideExit &&
               next_instruction.has_value() &&
               next_instruction->kind() ==
                   InstructionKind::InlineTagGuardWithSideExit)
            {
                InlineTagGuardWithSideExitInstruction guard =
                    instruction.as<InlineTagGuardWithSideExitInstruction>();
                InlineTagGuardWithSideExitInstruction next_guard =
                    next_instruction
                        ->as<InlineTagGuardWithSideExitInstruction>();
                SideExitBindingId binding_id = bindings.binding_for(guard.id());
                if(guard.expected_class().kind() ==
                       TaggedValueClassKind::MaskedEqual &&
                   guard.expected_class() == next_guard.expected_class() &&
                   binding_id == bindings.binding_for(next_guard.id()))
                {
                    AArch64Condition success_condition =
                        emit_combined_tagged_value_class_check(
                            assembler,
                            gpr(assignments.input(guard,
                                                  guard.value_operand_index)),
                            gpr(assignments.input(
                                next_guard, next_guard.value_operand_index)),
                            guard.expected_class());
                    assembler.b(invert_condition(success_condition),
                                side_exit_labels[binding_id.value()]);
                    return ConsumedInstructionCount::Two;
                }
            }

            emit_single_instruction(instruction, next_block);
            return ConsumedInstructionCount::One;
        };

        for(size_t block_index = 0; block_index < layout.size(); ++block_index)
        {
            const Block *block = layout[block_index];
            const Block *next_block = block_index + 1 == layout.size()
                                          ? nullptr
                                          : layout[block_index + 1];
            assembler.emitter().resolve(block_label(block_labels, block));

            for(Instruction parameter: block->parameters())
            {
                assert(is_block_parameter_kind(parameter.kind()));
                (void)parameter;
            }
            InstructionRange instructions = block->instructions();
            for(size_t instruction_index = 0;
                instruction_index < instructions.size();)
            {
                Instruction instruction =
                    block->instruction_at(instruction_index);
                std::optional<Instruction> next_instruction;
                if(instruction_index + 1 < instructions.size())
                {
                    next_instruction =
                        block->instruction_at(instruction_index + 1);
                }
                instruction_index += static_cast<size_t>(emit_instruction(
                    instruction, next_instruction, next_block));
            }
        }

        if(exits.empty())
            return reference_maps;
        assert(order.has_value());
        // Keep the deepest spill live until all parallel moves finish.
        const uint32_t delta = recovery_delta(graph);
        const uint32_t recovery_slots = std::max(
            frame_slots,
            delta + order->code_object()->get_interpreter_below_fp_slots());
        for(size_t i = 0; i < side_exit_labels.size(); ++i)
        {
            assembler.emitter().resolve(side_exit_labels[i]);
            const SideExitBinding &binding = exits[i];
            std::vector<TransitionInstruction> program =
                emit_side_exit_transition_program(*graph.storage(), *order,
                                                  binding);
            program.front().set_frame_adjustments(delta, recovery_slots);
            ConstantPoolEntry entry = assembler.add_transition_program(program);
            assembler.adr(XRegister(16), entry);
            assembler.b(targets.side_exit_thunk, XRegister(17));
        }
        return reference_maps;
    }

    namespace
    {
        Result<PublishedCode, JitCodeError>
        generate_code(const ControlFlowGraph &graph, CodeCache &cache,
                      const EffectiveAssignments &assignments,
                      const SideExitBindings &bindings,
                      AArch64ValuePoolMode pool_mode,
                      AArch64RuntimeTargets targets, FrameKind frame)
        {
            AArch64MacroAssembler assembler(pool_mode);
            const ReferenceMapBindings reference_maps = generate_assembly(
                graph, assignments, bindings, assembler, targets, frame);
            CodeAllocation allocation =
                CL_TRY(assembler.emitter().finalize(cache));
            ReferenceMapTable table = CL_TRY(reference_maps.finalize(
                graph, assembler, allocation.code.execute_address()));
            size_t tagged_value_count =
                assembler.emitter().tagged_value_count();
            CL_TRY(cache.publish(allocation));
            return Result<PublishedCode, JitCodeError>::ok(PublishedCode(
                allocation.code, allocation.constant_pool(),
                allocation.constant_pool_address(), tagged_value_count,
                allocation.encoded_code_size(), assignments.frame_layout(),
                std::move(table)));
        }
    }  // namespace

    Result<PublishedCode, JitCodeError>
    emit_aarch64_from_cfg(const ControlFlowGraph &graph,
                          const EffectiveAssignments &assignments,
                          CodeCache &cache, AArch64RuntimeTargets targets)
    {
        assert(graph.is_published());
        assert(graph.ir_level() == IRLevel::Machine);
        // Decide once on the allocated machine graph, including any copies
        // inserted during materialization. Both pool layouts use this decision.
        FrameKind frame = assignments.frame_layout().frame_size_in_slots()
                              ? FrameKind::Framed
                              : FrameKind::Frameless;
        for(const Block *block: graph.blocks())
        {
            for(Instruction instruction: block->instructions())
            {
                // Calls and slow-path polls overwrite the incoming LR.
                switch(instruction.kind())
                {
                    case InstructionKind::NativeCallWithRefMap:
                    case InstructionKind::DirectManagedCallWithRefMap:
                    case InstructionKind::IndirectManagedCallWithRefMap:
                    case InstructionKind::PollWithRefMap:
                    case InstructionKind::WriteBarrierChildFirst:
                    case InstructionKind::WriteBarrierOwnerFirst:
                    case InstructionKind::WriteBarrierOwnerOnly:
                    case InstructionKind::BoxF64:
                    case InstructionKind::NoSafepointCall:
                    case InstructionKind::RegisterLoadStack:
                    case InstructionKind::RegisterStoreStack:
                        frame = FrameKind::Framed;
                        break;
                    default:
                        break;
                }
                if(!stack_access_fits(instruction, assignments))
                {
                    return Result<PublishedCode, JitCodeError>::error(
                        JitCodeError::StackOffsetOutOfRange);
                }
            }
        }
        const SideExitBindings bindings = build_aarch64_side_exit_bindings(
            graph, assignments, recovery_delta(graph));
        if(!bindings.bindings().empty())
            frame = FrameKind::Framed;
        Result<PublishedCode, JitCodeError> near =
            generate_code(graph, cache, assignments, bindings,
                          AArch64ValuePoolMode::NearLiteral, targets, frame);
        if(near || near.error() != JitCodeError::PoolOutOfRange)
        {
            return near;
        }
        return generate_code(graph, cache, assignments, bindings,
                             AArch64ValuePoolMode::FarPageRelative, targets,
                             frame);
    }

}  // namespace cl::jit
