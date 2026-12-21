#include "jit/cfg_materializer.h"

#include <cassert>
#include <utility>
#include <variant>

namespace cl::jit::materializer_detail
{
    namespace
    {
        void append_parameter(GraphBuilder &builder, Block *block,
                              Instruction parameter)
        {
            switch(parameter.kind())
            {
                case InstructionKind::Parameter:
                    builder.append_parameter(
                        block, parameter.as<ParameterInstruction>());
                    return;
                case InstructionKind::ParameterF64:
                    builder.append_parameter(
                        block, parameter.as<ParameterF64Instruction>());
                    return;
                case InstructionKind::ParameterPointer:
                    builder.append_parameter(
                        block, parameter.as<ParameterPointerInstruction>());
                    return;
                default:
                    fatal("unexpected block parameter during CFG "
                          "materialization");
            }
        }

        PhysicalRegister resolve(AnyRegister reg, ScratchPair scratch)
        {
            if(auto *program = std::get_if<PhysicalRegister>(&reg))
            {
                return *program;
            }
            return std::get<ScratchRegister>(reg) == ScratchRegister::Saved
                       ? scratch.saved
                       : scratch.temporary;
        }

        void emit_class(GraphBuilder &builder, Block *block,
                        std::span<const InsertedCopy> copies,
                        ScratchPair scratch)
        {
            for(const auto &copy: copies)
            {
                if(auto *mov = std::get_if<Mov>(&copy))
                {
                    builder.emplace_instruction<RegisterMoveInstruction>(
                        block, resolve(mov->destination, scratch),
                        resolve(mov->source, scratch));
                }
                else if(auto *load = std::get_if<LoadStack>(&copy))
                {
                    builder.emplace_instruction<RegisterLoadStackInstruction>(
                        block, load->source,
                        resolve(load->destination, scratch));
                }
                else
                {
                    auto &store = std::get<StoreStack>(copy);
                    builder.emplace_instruction<RegisterStoreStackInstruction>(
                        block, store.destination,
                        resolve(store.source, scratch));
                }
            }
        }
    }  // namespace

    MaterializedBlockBuilder::MaterializedBlockBuilder(
        CompilationSession &session, const ControlFlowGraph &source,
        MaterializationScratch scratch)
        : builder_(session, IRLevel::Machine), scratch_(scratch)
    {
        assert(source.is_published() &&
               source.ir_level() == IRLevel::MachineSSA);
        assert(source.storage() == builder_.storage());
        assert(scratch.gpr.saved.register_class() == RegisterClass::GPR &&
               scratch.gpr.temporary.register_class() == RegisterClass::GPR &&
               scratch.gpr.saved != scratch.gpr.temporary);
        assert(scratch.simd.saved.register_class() == RegisterClass::SIMD &&
               scratch.simd.temporary.register_class() == RegisterClass::SIMD &&
               scratch.simd.saved != scratch.simd.temporary);

        // Allocate all targets before routing any arm, including backedges.
        rebuilt_.reserve(source.blocks().size());
        for(const Block *original: source.blocks())
        {
            Block *block = builder_.emplace_block();
            rebuilt_.emplace(original, block);
            builder_.set_loop_depth(block, original->loop_depth());
            for(auto parameter: original->parameters())
            {
                append_parameter(builder_, block, parameter);
            }
        }
        for(const Block *entry: source.exception_entry_blocks())
        {
            builder_.register_exception_entry_block(rebuilt_.at(entry));
        }
        if(source.bytecode_state_order())
        {
            builder_.set_bytecode_state_order(*source.bytecode_state_order());
        }
    }

    void MaterializedBlockBuilder::emit_copies(Block *block,
                                               const Copies &copies)
    {
        emit_class(builder_, block, copies.gpr, scratch_.gpr);
        emit_class(builder_, block, copies.simd, scratch_.simd);
    }

    void MaterializedBlockBuilder::emit_original(
        InstructionId original_instruction_id, const Copies &before)
    {
        emit_copies(current_, before);
        builder_.append_instruction(
            current_, builder_.storage()->instruction(original_instruction_id));
    }

    BlockEdge *MaterializedBlockBuilder::make_edge(const Arm &arm,
                                                   const BlockEdge &original)
    {
        Block *target = rebuilt_.at(arm.original_target);
        if(arm.needs_helper())
        {
            Block *helper = builder_.emplace_block();
            builder_.set_loop_depth(helper, current_->loop_depth());
            emit_copies(helper, arm.copies);
            builder_.emplace_instruction<UnconditionalBranchInstruction>(
                helper, builder_.make_block_edge(helper, target));
            target = helper;
        }
        // The arguments name uses in the source, even when a helper
        // performs the transfer. The helper itself has no SSA arguments.
        return builder_.make_block_edge(current_, target, original.arguments());
    }

    void MaterializedBlockBuilder::emit_unconditional_branch(
        InstructionId original_instruction_id, const Copies &before,
        const Arm &edge)
    {
        emit_copies(current_, before);
        UnconditionalBranchInstruction original =
            builder_.storage()
                ->instruction(original_instruction_id)
                .as<UnconditionalBranchInstruction>();
        auto branch =
            builder_.emplace_instruction<UnconditionalBranchInstruction>(
                current_, make_edge(edge, *original.edge()));
        overlay_.originals_.emplace(branch.id(), original_instruction_id);
    }

    void MaterializedBlockBuilder::emit_conditional_branch(
        InstructionId original_instruction_id, const Copies &before,
        const Arm &true_edge, const Arm &false_edge)
    {
        emit_copies(current_, before);
        ConditionalBranchInstruction original =
            builder_.storage()
                ->instruction(original_instruction_id)
                .as<ConditionalBranchInstruction>();
        // Helper order must be independent of argument evaluation order.
        auto *taken = make_edge(true_edge, *original.true_edge());
        auto *other = make_edge(false_edge, *original.false_edge());
        auto branch =
            builder_.emplace_instruction<ConditionalBranchInstruction>(
                current_, original.condition(), taken, other);
        overlay_.originals_.emplace(branch.id(), original_instruction_id);
    }

    MaterializedCFG MaterializedBlockBuilder::finalize()
    {
        return {builder_.finalize(), std::move(overlay_)};
    }
}  // namespace cl::jit::materializer_detail
