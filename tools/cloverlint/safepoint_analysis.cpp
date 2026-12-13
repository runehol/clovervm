#include "safepoint_analysis.h"

#include <algorithm>
#include <queue>

namespace cloverlint
{
    bool Freshness::join(const Freshness &other)
    {
        if(unknown)
            return false;
        if(other.unknown)
        {
            *this = {};
            return true;
        }
        auto before = dependencies.size();
        dependencies.insert(other.dependencies.begin(),
                            other.dependencies.end());
        return before != dependencies.size();
    }

    namespace
    {
        using State = std::vector<Freshness>;

        void apply_call(const EffectCall &call, State &state,
                        const SafepointAnalysis &analysis)
        {
            if(!analysis.may_safepoint(call.callee))
                return;
            State after(state.size());
            after[EffectProgram::fresh] = {false, {}};
            for(auto [param, slot]: call.bindings)
                if(analysis.preserves_freshness(call.callee, param))
                    after[slot] = state[slot];
            state = std::move(after);
        }

        State evaluate(const EffectProgram &program,
                       const SafepointAnalysis &analysis)
        {
            std::vector<State> inputs(program.blocks.size());
            auto &entry = inputs[program.entry];
            entry.resize(program.size);
            entry[EffectProgram::fresh] = {false, {}};
            entry[EffectProgram::prefix] = {false, {}};
            for(auto [param, slot]: program.outputs)
                entry[slot] = {false, {param}};

            std::queue<unsigned> pending;
            pending.push(program.entry);
            while(!pending.empty())
            {
                auto id = pending.front();
                pending.pop();
                State state = inputs[id];
                for(auto op: program.blocks[id].operations)
                {
                    if(op.kind == EffectOperation::Call)
                        apply_call(program.calls[op.source], state, analysis);
                    else
                        state[op.target] = state[op.source];
                }
                for(auto next: program.blocks[id].successors)
                {
                    auto &input = inputs[next];
                    bool changed = input.empty();
                    if(changed)
                        input = state;
                    else
                        for(unsigned i = 0; i < state.size(); ++i)
                            changed |= input[i].join(state[i]);
                    if(changed)
                        pending.push(next);
                }
            }
            auto &exit = inputs[program.exit];
            if(!exit.empty())
                for(auto op: program.blocks[program.exit].operations)
                    exit[op.target] = exit[op.source];
            return std::move(exit);
        }
    }  // namespace

    SafepointAnalysis::SafepointAnalysis(const CallGraph &graph)
        : effects_(graph.size()), witness_(graph.size())
    {
        std::queue<FunctionId> pending;
        for(FunctionId id = 0; id < graph.size(); ++id)
        {
            if(graph.name(id) == "cl::run_interpreter")
            {
                effects_[id].may_safepoint = true;
                pending.push(id);
            }
        }

        // The first edge reaching a caller gives a shortest path to the seed.
        while(!pending.empty())
        {
            auto callee = pending.front();
            pending.pop();
            for(const auto &edge: graph.callers(callee))
            {
                if(effects_[edge.caller].may_safepoint)
                    continue;
                effects_[edge.caller].may_safepoint = true;
                witness_[edge.caller] = edge;
                pending.push(edge.caller);
            }
        }

        // Recursive forwarding starts unproven. Only a change in the
        // callee's return facts requires another evaluation of its callers.
        std::vector<bool> queued(graph.size());
        auto enqueue = [&](FunctionId id) {
            if(!queued[id] && graph.programs().contains(id))
            {
                queued[id] = true;
                pending.push(id);
            }
        };
        for(const auto &[id, programs]: graph.programs())
            enqueue(id);
        while(!pending.empty())
        {
            auto id = pending.front();
            pending.pop();
            queued[id] = false;
            std::map<ParameterSlot, Freshness> outputs;
            for(const auto &program: graph.programs().at(id))
            {
                auto exit = evaluate(program, *this);
                for(auto [param, slot]: program.outputs)
                {
                    auto value = exit.empty() ? Freshness{} : exit[slot];
                    auto [it, inserted] = outputs.try_emplace(param, value);
                    if(!inserted)
                        it->second.join(value);
                }
            }
            if(outputs != effects_[id].outputs)
            {
                effects_[id].outputs = std::move(outputs);
                for(const auto &edge: graph.callers(id))
                    enqueue(edge.caller);
            }
        }
    }

    std::vector<CallEdge> SafepointAnalysis::explain(FunctionId id) const
    {
        std::vector<CallEdge> path;
        while(witness_[id])
        {
            path.push_back(*witness_[id]);
            id = witness_[id]->callee;
        }
        return path;
    }
}  // namespace cloverlint
