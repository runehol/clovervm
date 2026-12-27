#include "jit/cfg_materializer.h"

#include "jit/cfg_verifier.h"
#include "runtime/fatal.h"

#include <span>

#include <cassert>
#include <utility>
#include <variant>

namespace cl::jit::materializer_detail
{
    namespace
    {
        std::vector<ReferenceMap>
        project_reference_maps(const ControlFlowGraph &source,
                               const FrameLayout &layout,
                               std::span<const UnresolvedReferenceMap> maps)
        {
            const auto check = verify_reference_map_areas(source, maps);
            if(!check.valid)
                fatal(check.message);

            std::vector<ReferenceMap> result(maps.size());
            for(size_t i = 0; i < maps.size(); ++i)
            {
                auto &roots = result[i].locations;
                roots.reserve(maps[i].locations.size());
                for(PhysicalLocation location: maps[i].locations)
                    roots.push_back(layout.project(location));
            }
            return result;
        }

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

        PhysicalRegister resolve(const materializer::AnyRegister &reg,
                                 ScratchPair scratch)
        {
            using materializer::ScratchRegister;
            if(const auto *program = std::get_if<PhysicalRegister>(&reg))
            {
                return *program;
            }
            return std::get<ScratchRegister>(reg) == ScratchRegister::Saved
                       ? scratch.saved
                       : scratch.temporary;
        }

    }  // namespace

    MaterializedBlockBuilder::MaterializedBlockBuilder(
        CompilationSession &session, const ControlFlowGraph &source,
        MaterializationScratch scratch, FrameLayout frame_layout,
        std::vector<UnresolvedReferenceMap> reference_maps)
        : builder_(GraphBuilder::machine(
              session,
              project_reference_maps(source, frame_layout, reference_maps))),
          scratch_(scratch), frame_layout_(frame_layout)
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

    void
    MaterializedBlockBuilder::emit_copies(Block *block,
                                          const materializer::Copies &copies)
    {
        for(const materializer::InsertedCopy &copy: copies)
        {
            // Machine copy opcodes currently encode only eight-byte accesses.
            if(byte_width(copy.type) != 8)
            {
                fatal("unsupported Machine copy width");
            }
            const ScratchPair scratch = scratch_for(scratch_, copy.type);
            if(const auto *mov =
                   std::get_if<materializer::Mov>(&copy.operation))
            {
                builder_.emplace_instruction<RegisterMoveInstruction>(
                    block, resolve(mov->destination, scratch),
                    resolve(mov->source, scratch));
            }
            else if(const auto *load =
                        std::get_if<materializer::LoadStack>(&copy.operation))
            {
                builder_.emplace_instruction<RegisterLoadStackInstruction>(
                    block, frame_layout_.project(load->source),
                    resolve(load->destination, scratch));
            }
            else
            {
                const materializer::StoreStack &store =
                    std::get<materializer::StoreStack>(copy.operation);
                if(store.destination.kind() == StackLocationKind::FrameHeader)
                {
                    fatal("allocator-generated store into the frame header");
                }
                builder_.emplace_instruction<RegisterStoreStackInstruction>(
                    block, frame_layout_.project(store.destination),
                    resolve(store.source, scratch));
            }
        }
    }

    MaterializedCFG MaterializedBlockBuilder::finalize()
    {
        return {builder_.finalize(), std::move(overlay_)};
    }
}  // namespace cl::jit::materializer_detail
