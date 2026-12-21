#include "jit/aarch64_cfg_emitter.h"

#include "builtin_types/float.h"
#include "bytecode/code_object.h"
#include "jit/aarch64_assembler.h"
#include "jit/aarch64_jit_registers.h"
#include "jit/aarch64_transition.h"
#include "jit/compilation_storage.h"
#include "jit/control_flow_graph.h"
#include "jit/emission_assignments.h"
#include "jit/instruction.h"
#include "jit/location_assignments.h"
#include "jit/machine_address_internal.h"
#include "jit/transition_program_emitter.h"
#include "object_model/object.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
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

        XRegister gpr(PhysicalLocation location)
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

        DRegister f64(PhysicalLocation location)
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

        StackLocation stack(PhysicalLocation location)
        {
            if(!location.is_stack())
            {
                fatal("AArch64 emitter requires a stack-mapped value");
            }
            return location.stack();
        }

        int64_t stack_byte_offset(StackLocation stack)
        {
            static_assert(sizeof(Value) == 8);
            return static_cast<int64_t>(stack.frame_offset()) * sizeof(Value);
        }

        MachineAddress trusted_handler_address(TrustedHandlerTarget handler)
        {
            assert(handler != nullptr);
            return detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(handler));
        }

        MachineAddress box_float_address()
        {
            return detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&box_float));
        }

        template <typename Assignments>
        void emit_binary_logical_smi(AArch64MacroAssembler &assembler,
                                     const Assignments &assignments,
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

        template <typename Assignments>
        void emit_unary_arithmetic_f64(AArch64MacroAssembler &assembler,
                                       const Assignments &assignments,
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

        template <typename Assignments>
        void
        emit_binary_arithmetic_f64(AArch64MacroAssembler &assembler,
                                   const Assignments &assignments,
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

        template <typename Assignments>
        AArch64Condition emit_is_comparison(AArch64MacroAssembler &assembler,
                                            const Assignments &assignments,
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

        template <typename Assignments>
        AArch64Condition
        emit_binary_comparison_smi(AArch64MacroAssembler &assembler,
                                   const Assignments &assignments,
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

        template <typename Assignments>
        AArch64Condition
        emit_binary_comparison_f64(AArch64MacroAssembler &assembler,
                                   const Assignments &assignments,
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

        template <typename Assignments>
        void emit_tagged_boolean_from_flags(AArch64MacroAssembler &assembler,
                                            const Assignments &assignments,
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

    void emit_aarch64_copy(AArch64MacroAssembler &assembler,
                           RegisterMoveInstruction move)
    {
        auto dst = move.destination();
        auto src = move.source();
        assert(dst.register_class() == src.register_class());
        switch(dst.register_class())
        {
            case RegisterClass::GPR:
                assembler.mov(XRegister(dst.number()), XRegister(src.number()));
                return;
            case RegisterClass::SIMD:
                assembler.emit_fp_unary(FPUnaryOp::Mov, DRegister(dst.number()),
                                        DRegister(src.number()));
                return;
            case RegisterClass::Count:
                break;
        }
        fatal("invalid AArch64 move register class");
    }

    void emit_aarch64_copy(AArch64MacroAssembler &assembler,
                           RegisterLoadStackInstruction load)
    {
        auto dst = load.destination();
        auto offset = stack_byte_offset(load.source());
        switch(dst.register_class())
        {
            case RegisterClass::GPR:
                assembler.ldr(XRegister(dst.number()),
                              AArch64ManagedFramePointerRegister, offset);
                return;
            case RegisterClass::SIMD:
                assembler.ldr(DRegister(dst.number()),
                              AArch64ManagedFramePointerRegister, offset);
                return;
            case RegisterClass::Count:
                break;
        }
        fatal("invalid AArch64 load register class");
    }

    void emit_aarch64_copy(AArch64MacroAssembler &assembler,
                           RegisterStoreStackInstruction store)
    {
        auto src = store.source();
        auto offset = stack_byte_offset(store.destination());
        switch(src.register_class())
        {
            case RegisterClass::GPR:
                assembler.str(XRegister(src.number()),
                              AArch64ManagedFramePointerRegister, offset);
                return;
            case RegisterClass::SIMD:
                assembler.str(DRegister(src.number()),
                              AArch64ManagedFramePointerRegister, offset);
                return;
            case RegisterClass::Count:
                break;
        }
        fatal("invalid AArch64 store register class");
    }

    template <typename Assignments>
    static void generate_assembly(const ControlFlowGraph &original,
                                  const ControlFlowGraph &graph,
                                  const Assignments &assignments,
                                  const SideExitBindings &bindings,
                                  AArch64MacroAssembler &assembler,
                                  MachineAddress side_exit_thunk)
    {
        assert(original.storage() == graph.storage());
        const Block *entry = graph.normal_entry_block();
        assert(entry != nullptr);
        assert(graph.blocks()[0] == entry);
        assert(entry->predecessor_edges().empty());
        (void)entry;

        BlockLabels block_labels;
        block_labels.reserve(graph.blocks().size());
        for(const Block *block: graph.blocks())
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
                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(Uninitialized)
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

                CL_JIT_MACHINE_INSTRUCTION_CASE(RegisterMove, copy)
                {
                    emit_aarch64_copy(assembler, copy);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(RegisterLoadStack, copy)
                {
                    emit_aarch64_copy(assembler, copy);
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(RegisterStoreStack, copy)
                {
                    emit_aarch64_copy(assembler, copy);
                    break;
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

                CL_JIT_MACHINE_INSTRUCTION_CASE(LoadStack, load_instruction)
                {
                    assembler.ldr(gpr(assignments.result(instruction.id())),
                                  AArch64ManagedFramePointerRegister,
                                  stack_byte_offset(stack(assignments.input(
                                      load_instruction,
                                      load_instruction.source_operand_index))));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(LoadStackPointer,
                                                load_pointer_instruction)
                {
                    assembler.ldr(
                        gpr(assignments.result(instruction.id())),
                        AArch64ManagedFramePointerRegister,
                        stack_byte_offset(stack(assignments.input(
                            load_pointer_instruction,
                            load_pointer_instruction.source_operand_index))));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(LoadStackF64, load_instruction)
                {
                    assembler.ldr(
                        f64(assignments.result(load_instruction.id())),
                        AArch64ManagedFramePointerRegister,
                        stack_byte_offset(stack(assignments.input(
                            load_instruction,
                            load_instruction.source_operand_index))));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(StoreStack, store_instruction)
                {
                    assembler.str(gpr(assignments.input(
                                      store_instruction,
                                      store_instruction.source_operand_index)),
                                  AArch64ManagedFramePointerRegister,
                                  stack_byte_offset(stack(
                                      assignments.result(instruction.id()))));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(StoreStackPointer,
                                                store_pointer_instruction)
                {
                    assembler.str(
                        gpr(assignments.input(
                            store_pointer_instruction,
                            store_pointer_instruction.source_operand_index)),
                        AArch64ManagedFramePointerRegister,
                        stack_byte_offset(
                            stack(assignments.result(instruction.id()))));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(StoreStackF64,
                                                store_instruction)
                {
                    assembler.str(f64(assignments.input(
                                      store_instruction,
                                      store_instruction.source_operand_index)),
                                  AArch64ManagedFramePointerRegister,
                                  stack_byte_offset(stack(assignments.result(
                                      store_instruction.id()))));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(SaveLinkRegisterToFrame)
                {
                    assembler.str(
                        XRegister(30), AArch64ManagedFramePointerRegister,
                        FrameHeaderCompiledReturnPcOffset * sizeof(Value));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(
                    RestoreLinkRegisterFromFrame)
                {
                    assembler.ldr(
                        XRegister(30), AArch64ManagedFramePointerRegister,
                        FrameHeaderCompiledReturnPcOffset * sizeof(Value));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(TrustedHandlerCall,
                                                call_instruction)
                {
                    assert(gpr(assignments.result(call_instruction.id()))
                               .encoding() == 0);
                    for(size_t index = 0;
                        index < call_instruction.arguments().size(); ++index)
                    {
                        assert(
                            gpr(assignments.input(
                                    call_instruction,
                                    call_instruction.arguments_operand_index +
                                        index))
                                .encoding() == index + 1);
                    }
                    assembler.mov(XRegister(0), AArch64ThreadStateRegister);
                    assembler.bl(
                        trusted_handler_address(call_instruction.handler()));
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(BoxF64, box_instruction)
                {
                    PhysicalLocation source = assignments.input(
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
                        assembler.ldr(DRegister(0),
                                      AArch64ManagedFramePointerRegister,
                                      stack_byte_offset(source.stack()));
                    }
                    assert(gpr(assignments.result(box_instruction.id()))
                               .encoding() == 0);
                    assembler.mov(XRegister(0), AArch64ThreadStateRegister);
                    assembler.bl(box_float_address());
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

                CL_JIT_MACHINE_INSTRUCTION_CASE(Return, return_instruction)
                {
                    assert(
                        gpr(assignments.input(
                                return_instruction,
                                return_instruction.return_value_operand_index))
                            .encoding() == 0);
                    assert(gpr(assignments.input(
                                   return_instruction,
                                   return_instruction
                                       .return_code_object_operand_index))
                               .encoding() ==
                           AArch64CodeObjectRegister.encoding());
                    assert(gpr(assignments.input(
                                   return_instruction,
                                   return_instruction.return_pc_operand_index))
                               .encoding() ==
                           AArch64InterpreterPcRegister.encoding());

                    PhysicalLocation previous_frame_pointer = assignments.input(
                        return_instruction,
                        return_instruction
                            .previous_frame_pointer_operand_index);
                    if(previous_frame_pointer.is_register())
                    {
                        XRegister source = gpr(previous_frame_pointer);
                        if(source.encoding() !=
                           AArch64ManagedFramePointerRegister.encoding())
                        {
                            assembler.mov(AArch64ManagedFramePointerRegister,
                                          source);
                        }
                    }
                    else
                    {
                        assembler.ldr(
                            AArch64ManagedFramePointerRegister,
                            AArch64ManagedFramePointerRegister,
                            stack_byte_offset(previous_frame_pointer.stack()));
                    }
                    assembler.emit_ret();
                    break;
                }

                CL_JIT_MACHINE_INSTRUCTION_CASE(BareReturn, return_instruction)
                {
                    (void)gpr(assignments.input(
                        return_instruction,
                        return_instruction.return_value_operand_index));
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
                // The rebuilt branch has the actual targets, but only the
                // original edges record uses of the comparison result.
                InstructionId original_id =
                    assignments.original_id(branch.id());
                ConditionalBranchInstruction original_branch =
                    original.storage()
                        ->instruction(original_id)
                        .as<ConditionalBranchInstruction>();
                if(original_branch.condition().instruction_id() ==
                   instruction.id())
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
                        if(branch_edges_use_value(original_branch,
                                                  instruction.id()))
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

        for(size_t block_index = 0; block_index < graph.blocks().size();
            ++block_index)
        {
            const Block *block = graph.blocks()[block_index];
            const Block *next_block = block_index + 1 == graph.blocks().size()
                                          ? nullptr
                                          : graph.blocks()[block_index + 1];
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

        assert(side_exit_labels.empty() ||
               graph.bytecode_state_order().has_value());
        for(size_t i = 0; i < side_exit_labels.size(); ++i)
        {
            assembler.emitter().resolve(side_exit_labels[i]);
            const SideExitBinding &binding = exits[i];
            std::vector<TransitionInstruction> program =
                emit_side_exit_transition_program(
                    *graph.storage(), *graph.bytecode_state_order(), binding);
            ConstantPoolEntry entry = assembler.add_transition_program(program);
            assembler.adr(XRegister(16), entry);
            assembler.b(side_exit_thunk, XRegister(17));
        }
    }

    void generate_aarch64_assembly(const ControlFlowGraph &graph,
                                   const LocationAssignments &locations,
                                   AArch64MacroAssembler &assembler,
                                   MachineAddress side_exit_thunk)
    {
        assert(graph.is_published());
        assert(graph.ir_level() == IRLevel::MachineSSA);
        const LegacyAssignments assignments(locations);
        const SideExitBindings bindings =
            build_aarch64_side_exit_bindings(graph, assignments);
        generate_assembly(graph, graph, assignments, bindings, assembler,
                          side_exit_thunk);
    }

    namespace
    {
        template <typename Assignments>
        Result<PublishedCode, JitCodeError> generate_code(
            const ControlFlowGraph &original, const ControlFlowGraph &graph,
            CodeCache &cache, const Assignments &assignments,
            const SideExitBindings &bindings, AArch64ValuePoolMode pool_mode,
            MachineAddress side_exit_thunk)
        {
            AArch64MacroAssembler assembler(pool_mode);
            generate_assembly(original, graph, assignments, bindings, assembler,
                              side_exit_thunk);
            CodeAllocation allocation =
                CL_TRY(assembler.emitter().finalize(cache));
            size_t tagged_value_count =
                assembler.emitter().tagged_value_count();
            CL_TRY(cache.publish(allocation));
            return Result<PublishedCode, JitCodeError>::ok(PublishedCode(
                allocation.code, allocation.constant_pool(),
                allocation.constant_pool_address(), tagged_value_count,
                allocation.encoded_code_size()));
        }

        template <typename Assignments>
        Result<PublishedCode, JitCodeError>
        emit_with_pool_retry(const ControlFlowGraph &original,
                             const ControlFlowGraph &graph,
                             const Assignments &assignments, CodeCache &cache,
                             MachineAddress side_exit_thunk)
        {
            const SideExitBindings bindings =
                build_aarch64_side_exit_bindings(graph, assignments);
            Result<PublishedCode, JitCodeError> near = generate_code(
                original, graph, cache, assignments, bindings,
                AArch64ValuePoolMode::NearLiteral, side_exit_thunk);
            if(near || near.error() != JitCodeError::PoolOutOfRange)
            {
                return near;
            }
            return generate_code(original, graph, cache, assignments, bindings,
                                 AArch64ValuePoolMode::FarPageRelative,
                                 side_exit_thunk);
        }
    }  // namespace

    Result<PublishedCode, JitCodeError>
    emit_aarch64_from_cfg(const ControlFlowGraph &graph,
                          const LocationAssignments &locations,
                          CodeCache &cache, MachineAddress side_exit_thunk)
    {
        assert(graph.is_published());
        assert(graph.ir_level() == IRLevel::MachineSSA);
        const LegacyAssignments assignments(locations);
        return emit_with_pool_retry(graph, graph, assignments, cache,
                                    side_exit_thunk);
    }

    Result<PublishedCode, JitCodeError>
    emit_aarch64_from_cfg(const ControlFlowGraph &original,
                          const ControlFlowGraph &graph,
                          const EffectiveAssignments &assignments,
                          CodeCache &cache, MachineAddress side_exit_thunk)
    {
        assert(original.is_published());
        assert(original.ir_level() == IRLevel::MachineSSA);
        assert(graph.is_published());
        assert(graph.ir_level() == IRLevel::Machine);
        return emit_with_pool_retry(original, graph, assignments, cache,
                                    side_exit_thunk);
    }

}  // namespace cl::jit
