#include "jit/ir_print.h"

#include "jit/compilation_storage.h"
#include "jit/control_flow_graph.h"
#include "jit/emission_assignments.h"
#include "jit/instruction.h"
#include "runtime/fatal.h"

#include <fmt/format.h>

#include <bit>
#include <cassert>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace cl::jit
{
    const char *register_class_name(RegisterClass register_class)
    {
        switch(register_class)
        {
            case RegisterClass::GPR:
                return "gpr";
            case RegisterClass::SIMD:
                return "simd";
            case RegisterClass::Count:
                break;
        }
        fatal("invalid register class in JIT dump");
    }

    namespace
    {
        std::string format_register(PhysicalRegister reg)
        {
            switch(reg.register_class())
            {
                case RegisterClass::GPR:
                    return fmt::format("x{}", reg.number());
                case RegisterClass::SIMD:
                    return fmt::format("v{}", reg.number());
                case RegisterClass::Count:
                    break;
            }
            fatal("invalid register class in JIT dump");
        }

        std::string format_stack_offset(StackOffset offset)
        {
            const int64_t bytes = offset.byte_offset();
            if(bytes == 0)
                return "[fp]";
            return bytes < 0 ? fmt::format("[fp - {}]", -bytes)
                             : fmt::format("[fp + {}]", bytes);
        }

        std::string format_resolved_location(ResolvedLocation location)
        {
            return location.is_register()
                       ? format_register(location.reg())
                       : format_stack_offset(location.stack());
        }

        class IRPrintState
        {
        public:
            explicit IRPrintState(
                const ControlFlowGraph &graph,
                const EffectiveAssignments *assignments = nullptr)
                : graph_(graph), assignments_(assignments)
            {
                assert(graph.is_published());
                for(size_t index = 0; index < graph.blocks().size(); ++index)
                {
                    const Block *block = graph.blocks()[index];
                    assert(block != nullptr);
                    blocks_.emplace(block, index);
                    for(Instruction parameter: block->parameters())
                    {
                        add_result(parameter);
                    }
                    for(Instruction instruction: block->instructions())
                    {
                        add_result(instruction);
                    }
                }
            }

            const ControlFlowGraph &graph() const { return graph_; }

            size_t block_id(const Block *block) const
            {
                auto found = blocks_.find(block);
                assert(found != blocks_.end());
                return found->second;
            }

            size_t result_id(InstructionId instruction) const
            {
                auto found = results_.find(instruction.value());
                assert(found != results_.end());
                return found->second;
            }

            void print_definition(fmt::memory_buffer &out,
                                  Instruction instruction) const
            {
                const InstructionId id = instruction.id();
                fmt::format_to(std::back_inserter(out), "%{}", result_id(id));
                // Forwarding guards name an SSA value but have no result
                // occurrence.
                if(assignments_ &&
                   instruction_kind_metadata(instruction.kind())
                           .result_definition_kind == ResultDefinitionKind::Def)
                {
                    fmt::format_to(
                        std::back_inserter(out), "@{}",
                        format_resolved_location(assignments_->result(id)));
                }
            }

            const EffectiveAssignments *assignments() const
            {
                return assignments_;
            }

            size_t heap_value_id(Value value)
            {
                assert(value.is_ptr());
                uintptr_t bits = static_cast<uintptr_t>(value.as.integer);
                return id_for(heap_values_, bits);
            }

            size_t compiled_target_id(const JitCodeObject *target)
            {
                return id_for(compiled_targets_, target);
            }

            size_t shape_id(const Shape *shape)
            {
                return id_for(shapes_, shape);
            }

            size_t validity_id(const ValidityCell *validity)
            {
                return id_for(validities_, validity);
            }

        private:
            void add_result(Instruction instruction)
            {
                if(instruction.result_class() != ResultClass::None)
                {
                    results_.emplace(instruction.id().value(), results_.size());
                }
            }

            template <typename Key>
            static size_t id_for(std::unordered_map<Key, size_t> &ids, Key key)
            {
                auto [position, inserted] = ids.emplace(key, ids.size());
                (void)inserted;
                return position->second;
            }

            const ControlFlowGraph &graph_;
            const EffectiveAssignments *assignments_;
            std::unordered_map<const Block *, size_t> blocks_;
            std::unordered_map<uint32_t, size_t> results_;
            std::unordered_map<uintptr_t, size_t> heap_values_;
            std::unordered_map<const JitCodeObject *, size_t> compiled_targets_;
            std::unordered_map<const Shape *, size_t> shapes_;
            std::unordered_map<const ValidityCell *, size_t> validities_;
        };

        std::string instruction_mnemonic(std::string_view class_name)
        {
            if(class_name == "ConditionalBranch")
            {
                return "cond_br";
            }
            if(class_name == "UnconditionalBranch")
            {
                return "br";
            }

            std::string result;
            result.reserve(class_name.size() + 4);
            for(size_t index = 0; index < class_name.size(); ++index)
            {
                char ch = class_name[index];
                bool uppercase =
                    std::isupper(static_cast<unsigned char>(ch)) != 0;
                bool previous_lower =
                    index > 0 && std::islower(static_cast<unsigned char>(
                                     class_name[index - 1])) != 0;
                bool next_lower = index + 1 < class_name.size() &&
                                  std::islower(static_cast<unsigned char>(
                                      class_name[index + 1])) != 0;
                bool previous_upper =
                    index > 0 && std::isupper(static_cast<unsigned char>(
                                     class_name[index - 1])) != 0;
                if(uppercase && index > 0 &&
                   (previous_lower || (previous_upper && next_lower)))
                {
                    result.push_back('_');
                }
                result.push_back(static_cast<char>(
                    std::tolower(static_cast<unsigned char>(ch))));
            }
            return result;
        }

        class OperationPrinter
        {
        public:
            OperationPrinter(fmt::memory_buffer &out, IRPrintState &state,
                             const Instruction &instruction,
                             std::string_view class_name)
                : out_(out), state_(state), instruction_(instruction)
            {
                if(instruction.result_class() != ResultClass::None)
                {
                    state_.print_definition(out_, instruction);
                    write(" = ");
                }
                write(instruction_mnemonic(class_name));
            }

            template <typename Ref>
            void fixed_operand(Ref reference, size_t index)
            {
                operand_separator();
                print_input(reference.instruction_id(), index);
            }

            template <typename Range>
            void variadic_operand(const Range &range, size_t first)
            {
                operand_separator();
                write("[");
                for(size_t index = 0; index < range.size(); ++index)
                {
                    if(index != 0)
                    {
                        write(", ");
                    }
                    print_input(range[index].instruction_id(), first + index);
                }
                write("]");
            }

            void attribute_JitCodeObject(std::string_view name,
                                         JitCodeObject *target)
            {
                attribute_separator(name);
                format("jit{}", state_.compiled_target_id(target));
            }

            void attribute_Shape(std::string_view name, Shape *shape)
            {
                attribute_separator(name);
                format("<shape{}>", state_.shape_id(shape));
            }

            void attribute_ValidityCell(std::string_view name,
                                        ValidityCell *validity)
            {
                attribute_separator(name);
                format("<validity{}>", state_.validity_id(validity));
            }

            void attribute_TaggedValueClass(std::string_view name,
                                            TaggedValueClass value_class)
            {
                attribute_separator(name);
                if(value_class == TaggedValueClass::any_inline())
                {
                    write("any_inline");
                    return;
                }
                if(value_class == TaggedValueClass::pointer())
                {
                    write("pointer");
                    return;
                }
                if(value_class == TaggedValueClass::smi())
                {
                    write("smi");
                    return;
                }
                if(value_class == TaggedValueClass::boolean())
                {
                    write("boolean");
                    return;
                }
                if(value_class == TaggedValueClass::not_present())
                {
                    write("not_present");
                    return;
                }
                if(value_class == TaggedValueClass::smi_or_boolean())
                {
                    write("smi_or_boolean");
                    return;
                }
                switch(value_class.kind())
                {
                    case TaggedValueClassKind::MaskedEqual:
                        format("masked_equal(mask={:#x}, expected={:#x})",
                               value_class.mask(), value_class.expected());
                        return;
                    case TaggedValueClassKind::MaskedNonZero:
                        format("masked_nonzero(mask={:#x})",
                               value_class.mask());
                        return;
                }
            }

            void attribute_ValueConstant(std::string_view name, Value value)
            {
                attribute_separator(name);
                print_value(value);
            }

            void attribute_ByteOffset(std::string_view name, int64_t value)
            {
                attribute_separator(name);
                format("{}", value);
            }

            void attribute_SlotIndex(std::string_view name, uint32_t value)
            {
                attribute_separator(name);
                format("{}", value);
            }

            void attribute_F64Bits(std::string_view name, uint64_t bits)
            {
                attribute_separator(name);
                format("{} ({:#018x})", std::bit_cast<double>(bits), bits);
            }

            void attribute_PhysicalRegister(std::string_view name,
                                            PhysicalRegister reg)
            {
                attribute_separator(name);
                write(format_register(reg));
            }

            void attribute_StackOffset(std::string_view name,
                                       StackOffset offset)
            {
                attribute_separator(name);
                write(format_stack_offset(offset));
            }

            void attribute_BytecodePCOffset(std::string_view name,
                                            BytecodePCOffset pc_offset)
            {
                attribute_separator(name);
                format("{}", pc_offset);
            }

            void attribute_ReferenceMapId(std::string_view name,
                                          ReferenceMapId id)
            {
                attribute_separator(name);
                format("rm{}", id.value());
                if(state_.graph().ir_level() != IRLevel::Machine)
                    return;

                const auto roots = state_.graph().reference_map(id);
                write(" [");
                for(size_t i = 0; i < roots.size(); ++i)
                {
                    if(i != 0)
                        write(", ");
                    write(format_resolved_location(roots[i]));
                }
                write("]");
            }

            void attribute_SideExitRegionId(std::string_view name,
                                            SideExitRegionId region)
            {
                attribute_separator(name);
                format("sr{}", region.value());
            }

            void attribute_BlockEdge(std::string_view name, BlockEdge *edge)
            {
                assert(edge != nullptr);
                attribute_separator(name);
                format("bb{}", state_.block_id(edge->target()));
                if(!edge->arguments().empty())
                {
                    write("(");
                    for(size_t index = 0; index < edge->arguments().size();
                        ++index)
                    {
                        if(index != 0)
                        {
                            write(", ");
                        }
                        print_result_reference(
                            edge->arguments()[index].instruction_id());
                    }
                    write(")");
                }
            }

            void attribute_NativeCallTarget(std::string_view name,
                                            NativeCallTarget target)
            {
                attribute_separator(name);
                write("<trusted_handler>");
                if(target.effects == TrustedHandlerEffects::None)
                    return;
                attribute_separator("effects");
                bool first = true;
                auto flag = [&](TrustedHandlerEffects effect,
                                std::string_view label) {
                    if(!has_trusted_handler_effects(target.effects, effect))
                        return;
                    if(!first)
                        write("|");
                    write(label);
                    first = false;
                };
                flag(TrustedHandlerEffects::Allocate, "Allocate");
                flag(TrustedHandlerEffects::MutateExistingObjects,
                     "MutateExistingObjects");
                flag(TrustedHandlerEffects::MayRaise, "MayRaise");
                flag(TrustedHandlerEffects::CallPython, "CallPython");
                flag(TrustedHandlerEffects::MayEnterSafepoint,
                     "MayEnterSafepoint");
            }

            void finish()
            {
                if(has_attributes_)
                {
                    write("}");
                }
            }

        private:
            void operand_separator()
            {
                write(has_operands_ ? ", " : " ");
                has_operands_ = true;
            }

            void attribute_separator(std::string_view name)
            {
                if(!has_attributes_)
                {
                    write(" {");
                    has_attributes_ = true;
                }
                else
                {
                    write(", ");
                }
                write(name);
                write(" = ");
            }

            void print_input(InstructionId id, size_t index)
            {
                print_result_reference(id);
                if(const EffectiveAssignments *assignments =
                       state_.assignments())
                {
                    write("@");
                    write(format_resolved_location(
                        assignments->input(instruction_, index)));
                }
            }

            void print_result_reference(InstructionId instruction)
            {
                format("%{}", state_.result_id(instruction));
            }

            void print_value(Value value)
            {
                if(value == Value::None())
                {
                    write("none");
                }
                else if(value == Value::True())
                {
                    write("true");
                }
                else if(value == Value::False())
                {
                    write("false");
                }
                else if(value == Value::NotImplemented())
                {
                    write("not_implemented");
                }
                else if(value == Value::Ellipsis())
                {
                    write("ellipsis");
                }
                else if(value.is_not_present())
                {
                    write("not_present");
                }
                else if(value.is_exception_marker())
                {
                    write("exception");
                }
                else if(value.is_smi())
                {
                    format("{}", value.get_smi());
                }
                else
                {
                    format("<value{}>", state_.heap_value_id(value));
                }
            }

            void write(std::string_view text)
            {
                fmt::format_to(std::back_inserter(out_), "{}", text);
            }

            template <typename... Args>
            void format(fmt::format_string<Args...> pattern, Args &&...args)
            {
                fmt::format_to(std::back_inserter(out_), pattern,
                               std::forward<Args>(args)...);
            }

            fmt::memory_buffer &out_;
            IRPrintState &state_;
            const Instruction &instruction_;
            bool has_operands_ = false;
            bool has_attributes_ = false;
        };

        void print_instruction(fmt::memory_buffer &out, IRPrintState &state,
                               const Instruction &instruction)
        {
            // Explicit copies have locations in attributes and no SSA result.
            auto copy = [&](std::string_view destination, std::string_view name,
                            std::string_view source) {
                fmt::format_to(std::back_inserter(out), "{} = {} {}",
                               destination, name, source);
            };
            switch(instruction.kind())
            {
                case InstructionKind::RegisterMove:
                    {
                        auto move = instruction.as<RegisterMoveInstruction>();
                        return copy(format_register(move.destination()), "mov",
                                    format_register(move.source()));
                    }
                case InstructionKind::RegisterLoadStack:
                    {
                        auto load =
                            instruction.as<RegisterLoadStackInstruction>();
                        return copy(format_register(load.destination()), "load",
                                    format_stack_offset(load.source()));
                    }
                case InstructionKind::RegisterStoreStack:
                    {
                        auto store =
                            instruction.as<RegisterStoreStackInstruction>();
                        return copy(format_stack_offset(store.destination()),
                                    "store", format_register(store.source()));
                    }
                default:
                    break;
            }
            switch(instruction.kind())
            {
#define CL_IR_PRINT_FIXED(name, ...)                                           \
    printer.fixed_operand(concrete.name(), concrete.name##_operand_index);
#define CL_IR_PRINT_VARIADIC(name, ...)                                        \
    printer.variadic_operand(concrete.name(), concrete.name##_operand_index);
#define CL_IR_PRINT_PROGRAM_VALUES(name, role)                                 \
    printer.variadic_operand(concrete.name(), concrete.name##_operand_index);
#define CL_IR_PRINT_ATTRIBUTE(name, attribute_class)                           \
    printer.attribute_##attribute_class(#name, concrete.name());
#define CL_IR_PRINT_SUBKIND(subkind, family, operands, attributes)             \
    case InstructionKind::subkind:                                             \
        {                                                                      \
            const subkind##Instruction &concrete =                             \
                instruction.as<subkind##Instruction>();                        \
            (void)concrete;                                                    \
            OperationPrinter printer(out, state, instruction, #subkind);       \
            operands(CL_IR_PRINT_FIXED, CL_IR_PRINT_VARIADIC,                  \
                     CL_IR_PRINT_PROGRAM_VALUES)                               \
                attributes(CL_IR_PRINT_ATTRIBUTE) printer.finish();            \
            return;                                                            \
        }
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    subkinds(CL_IR_PRINT_SUBKIND, name, operands, attributes)
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_IR_PRINT_SUBKIND(name, name, operands, attributes)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_IR_PRINT_SUBKIND
#undef CL_IR_PRINT_ATTRIBUTE
#undef CL_IR_PRINT_PROGRAM_VALUES
#undef CL_IR_PRINT_VARIADIC
#undef CL_IR_PRINT_FIXED
            }
            assert(false);
        }

        void print_parameter(fmt::memory_buffer &out, IRPrintState &state,
                             const Instruction &parameter)
        {
            state.print_definition(out, parameter);
            switch(parameter.value_representation())
            {
                case ValueRepresentation::TaggedValue:
                    return;
                case ValueRepresentation::F64:
                    fmt::format_to(std::back_inserter(out), ": f64");
                    return;
                case ValueRepresentation::Pointer:
                    fmt::format_to(std::back_inserter(out), ": ptr");
                    return;
                case ValueRepresentation::None:
                case ValueRepresentation::Count:
                    break;
            }
            assert(false);
        }

        std::string buffer_string(const fmt::memory_buffer &buffer)
        {
            return {buffer.data(), buffer.size()};
        }
    }  // namespace

    static std::string format_graph(const ControlFlowGraph &graph,
                                    const EffectiveAssignments *assignments)
    {
        IRPrintState state(graph, assignments);
        fmt::memory_buffer out;
        fmt::format_to(std::back_inserter(out), "graph");
        if(graph.bytecode_state_order().has_value())
        {
            const BytecodeStateOrder &order = *graph.bytecode_state_order();
            fmt::format_to(std::back_inserter(out),
                           " state(acc, thread, fp[{}..0]",
                           order.highest_frame_offset());
            if(order.lowest_frame_offset() < 0)
                fmt::format_to(std::back_inserter(out), ", fp[{}..{}]",
                               local_register(0), order.lowest_frame_offset());
            fmt::format_to(std::back_inserter(out), ")");
        }
        fmt::format_to(std::back_inserter(out), " {{\n");

        for(size_t block_index = 0; block_index < graph.blocks().size();
            ++block_index)
        {
            const Block &block = *graph.blocks()[block_index];
            if(block_index != 0)
            {
                fmt::format_to(std::back_inserter(out), "\n");
            }
            fmt::format_to(std::back_inserter(out), "bb{}",
                           state.block_id(&block));
            if(!block.parameters().empty())
            {
                fmt::format_to(std::back_inserter(out), "(");
                for(size_t index = 0; index < block.parameters().size();
                    ++index)
                {
                    if(index != 0)
                    {
                        fmt::format_to(std::back_inserter(out), ", ");
                    }
                    print_parameter(out, state, block.parameter_at(index));
                }
                fmt::format_to(std::back_inserter(out), ")");
            }
            if(block.loop_depth() != 0)
            {
                fmt::format_to(std::back_inserter(out), " {{loop_depth = {}}}",
                               block.loop_depth());
            }
            fmt::format_to(std::back_inserter(out), ":\n");

            for(Instruction instruction: block.instructions())
            {
                fmt::format_to(std::back_inserter(out), "  ");
                print_instruction(out, state, instruction);
                fmt::format_to(std::back_inserter(out), "\n");
            }
        }
        fmt::format_to(std::back_inserter(out), "}}\n");
        return buffer_string(out);
    }

    std::string format_ir(const ControlFlowGraph &graph)
    {
        return format_graph(graph, nullptr);
    }

    std::string format_ir(const ControlFlowGraph &graph,
                          const EffectiveAssignments &assignments)
    {
        assert(graph.ir_level() == IRLevel::Machine);
        return format_graph(graph, &assignments);
    }

    std::string format_instruction(const ControlFlowGraph &graph,
                                   const Instruction &instruction)
    {
        IRPrintState state(graph);
        fmt::memory_buffer out;
        print_instruction(out, state, instruction);
        return buffer_string(out);
    }

}  // namespace cl::jit
