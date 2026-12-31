#ifndef CL_JIT_GRAPH_BUILDER_H
#define CL_JIT_GRAPH_BUILDER_H

#include "jit/compilation_session.h"
#include "jit/instruction.h"
#include "jit/reference_map.h"
#include "jit/side_exit_region_id.h"

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    class SideExitRegion;

    template <typename T>
    concept ParameterInstructionType =
        std::same_as<T, ParameterInstruction> ||
        std::same_as<T, ParameterF64Instruction> ||
        std::same_as<T, ParameterPointerInstruction>;

    // Construction and rewriting APIs use one ownership vocabulary:
    //
    //   make     allocate a storage-owned object without attaching it;
    //   append   attach an existing object to the end of a specified container;
    //   emplace  allocate and attach to the end in one operation.
    //
    // Keeping these operations distinct lets callers prepare unpublished
    // objects before placement while making the common allocate-and-attach path
    // explicit. Published-graph rewriters follow the same convention.
    class GraphBuilder
    {
    public:
        static GraphBuilder core(CompilationSession &session);
        static GraphBuilder machine_ssa(CompilationSession &session);
        static GraphBuilder machine(CompilationSession &session,
                                    std::vector<ReferenceMap> reference_maps);

        GraphBuilder(const GraphBuilder &) = delete;
        GraphBuilder &operator=(const GraphBuilder &) = delete;
        GraphBuilder(GraphBuilder &&) = delete;
        GraphBuilder &operator=(GraphBuilder &&) = delete;

        // MachineSSA reserves empty maps. Machine receives the completed array.
        ReferenceMapId emplace_reference_map();

        Block *make_block();
        void append_block(Block *block);
        Block *emplace_block();
        void emplace_n_blocks(size_t count);

        Block *block_at(size_t index) const;
        size_t block_count() const;
        void register_exception_entry_block(Block *block);
        CompilationStorage *storage() const { return storage_; }
        void set_loop_depth(Block *block, uint32_t loop_depth);
        void set_bytecode_state_order(const BytecodeStateOrder &order);

        template <typename T> T retain_and_pin_value(T value)
        {
            return session_->retain_and_pin_value(value);
        }

        template <typename T, typename... Args>
        T make_instruction(Args &&...args)
        {
            assert_can_build();
            return storage_->make_instruction<T>(std::forward<Args>(args)...);
        }

        void append_instruction(Block *block, Instruction instruction);

        template <typename T, typename... Args>
        T emplace_instruction(Block *block, Args &&...args)
        {
            T instruction = make_instruction<T>(std::forward<Args>(args)...);
            append_instruction(block, instruction);
            return instruction;
        }

        template <ParameterInstructionType T>
        void append_parameter(Block *block, T parameter)
        {
            assert_can_mutate(block);
            block->append_parameter(parameter);
        }

        template <ParameterInstructionType T, typename... Args>
        T emplace_parameter(Block *block, Args &&...args)
        {
            T parameter = make_instruction<T>(std::forward<Args>(args)...);
            append_parameter(block, parameter);
            return parameter;
        }

        BlockEdge *
        make_block_edge(Block *source, Block *target,
                        std::span<const ProgramValueRef> arguments = {});

        SideExitRegion *
        make_side_exit_region(std::span<const InstructionId> parameter_ids,
                              std::span<const InstructionId> instruction_ids);

        ControlFlowGraph *finalize();

    private:
        GraphBuilder(CompilationSession &session, IRLevel ir_level,
                     std::vector<ReferenceMap> reference_maps);
        void assert_can_build() const;
        void assert_can_mutate(const Block *block) const;

        CompilationSession *session_;
        CompilationStorage *storage_;
        ControlFlowGraph *graph_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_GRAPH_BUILDER_H
