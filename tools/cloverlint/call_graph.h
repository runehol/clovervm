#ifndef CL_CLOVERLINT_CALL_GRAPH_H
#define CL_CLOVERLINT_CALL_GRAPH_H

#include <compare>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cloverlint
{
    using FunctionId = size_t;

    struct SourceLocation
    {
        std::string file;
        unsigned line;
        unsigned column;
    };

    struct CallEdge
    {
        FunctionId caller;
        FunctionId callee;
        SourceLocation location;
    };

    struct ParameterSlot
    {
        enum class Kind
        {
            Argument,
            Receiver
        };
        Kind kind = Kind::Argument;
        unsigned parameter;
        std::optional<unsigned> field = std::nullopt;

        ParameterSlot(unsigned parameter,
                      std::optional<unsigned> field = std::nullopt)
            : parameter(parameter), field(field)
        {
        }
        static ParameterSlot receiver()
        {
            ParameterSlot slot{0};
            slot.kind = Kind::Receiver;
            return slot;
        }
        ParameterSlot member(unsigned index) const
        {
            auto slot = *this;
            slot.field = index;
            return slot;
        }
        auto operator<=>(const ParameterSlot &) const = default;
    };

    // Local indices in the transfer program. No Clang objects survive
    // collection. These three sources are available in every function.
    using StorageId = unsigned;
    struct EffectCall
    {
        std::optional<FunctionId> callee;
        std::map<ParameterSlot, StorageId> bindings;
        std::map<ParameterSlot, StorageId> inputs;
        std::optional<StorageId> result;
    };

    // A snapshot is a private copy. An unordered sibling can run on
    // either side of the read, regardless of Clang's chosen CFG order.
    struct ArgumentSnapshot
    {
        StorageId target;
        StorageId source;
        std::vector<unsigned> sibling_calls;
    };

    struct EffectOperation
    {
        enum Kind
        {
            Copy,
            Call
        } kind;
        StorageId target;
        unsigned source;  // Storage index for Copy, call index for Call.
    };

    struct EffectBlock
    {
        std::vector<EffectOperation> operations;
        std::vector<unsigned> successors;
    };

    struct EffectProgram
    {
        static constexpr StorageId unknown = 0;
        static constexpr StorageId fresh = 1;
        static constexpr StorageId prefix = 2;
        StorageId size = 3;
        unsigned entry = 0;
        unsigned exit = 0;
        std::map<ParameterSlot, StorageId> inputs;
        std::map<ParameterSlot, StorageId> outputs;
        std::set<StorageId> escapes;
        std::optional<StorageId> result;
        std::vector<EffectBlock> blocks;
        std::vector<EffectCall> calls;
        std::vector<ArgumentSnapshot> snapshots;
    };

    class CallGraph
    {
    public:
        FunctionId add_function(std::string identity, std::string name);
        std::optional<FunctionId>
        find_function(const std::string &identity) const;
        void add_call(CallEdge edge);
        EffectProgram &program(FunctionId id)
        {
            return programs_[id].emplace_back();
        }
        const auto &programs() const { return programs_; }
        size_t size() const { return functions_.size(); }
        const std::string &name(FunctionId id) const
        {
            return functions_[id].name;
        }
        std::span<const CallEdge> callers(FunctionId id) const
        {
            return functions_[id].callers;
        }

    private:
        struct Function
        {
            std::string name;
            std::vector<CallEdge> callers;
        };
        std::unordered_map<std::string, FunctionId> ids_;
        std::vector<Function> functions_;
        std::map<FunctionId, std::vector<EffectProgram>> programs_;
    };
}  // namespace cloverlint

#endif
