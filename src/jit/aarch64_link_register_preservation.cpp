#include "jit/aarch64_link_register_preservation.h"

#include "jit/control_flow_graph.h"
#include "jit/graph_rewriter.h"

#include <cassert>

namespace cl::jit
{
    namespace
    {
        constexpr bool may_emit_call(InstructionKind kind)
        {
            return kind == InstructionKind::ManagedCallWithRefMap ||
                   kind == InstructionKind::ManagedClosureCallWithRefMap ||
                   kind == InstructionKind::NativeCallWithRefMap ||
                   kind == InstructionKind::NoSafepointCall ||
                   kind == InstructionKind::BoxF64 ||
                   kind == InstructionKind::PollWithRefMap;
        }
    }  // namespace

    RewriteSummary
    insert_aarch64_link_register_preservation(CompilationSession &session,
                                              ControlFlowGraph &graph)
    {
        assert(graph.is_published());
        assert(graph.ir_level() == IRLevel::MachineSSA);

        bool has_call = false;
        for(const Block *block: graph.blocks())
        {
            for(Instruction instruction: block->instructions())
            {
                has_call |= may_emit_call(instruction.kind());
            }
        }
        if(!has_call)
        {
            return {};
        }

        struct Callback
        {
            const Block *entry;

            RewriteInsertion at_block_entry(RewriteContext &context,
                                            const GraphQueries &,
                                            const Block &block)
            {
                if(&block != entry)
                {
                    return RewriteInsertion::none();
                }
                return RewriteInsertion::insert({context.make_instruction<
                    SaveLinkRegisterToFrameInstruction>()});
            }

            RewriteInsertion before_instruction(RewriteContext &context,
                                                const GraphQueries &,
                                                const Block &,
                                                const Instruction &instruction)
            {
                if(instruction.kind() != InstructionKind::Return &&
                   instruction.kind() != InstructionKind::BareReturn)
                {
                    return RewriteInsertion::none();
                }
                return RewriteInsertion::insert({context.make_instruction<
                    RestoreLinkRegisterFromFrameInstruction>()});
            }
        } callback{graph.normal_entry_block()};

        GraphRewriter rewriter(session, graph);
        return rewriter.rewrite_instructions(
            InstructionTraversal(), RewriteInput::Normalized, callback);
    }

}  // namespace cl::jit
