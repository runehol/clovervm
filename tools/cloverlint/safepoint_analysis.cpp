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

        ParameterEffects parameter_effects(const EffectCall &call,
                                           ParameterSlot param,
                                           const SafepointAnalysis &analysis)
        {
            if(call.callee)
            {
                const auto &parameters =
                    analysis.effects(*call.callee).parameters;
                auto it = parameters.find(param);
                if(it != parameters.end())
                    return it->second;
            }
            // An opaque writable binding can be changed or retained.
            return {true, true};
        }

        // Compute possible effects first. Absence of a write is meaningful
        // only once this fixed point has converged.
        bool propagate_writes(const EffectProgram &program,
                              FunctionEffects &summary,
                              const SafepointAnalysis &analysis)
        {
            std::map<StorageId, ParameterEffects> facts;
            for(auto slot: program.escapes)
                facts[slot].may_escape = true;
            for(const auto &block: program.blocks)
                for(auto op: block.operations)
                    if(op.kind == EffectOperation::Copy)
                        facts[op.target].may_write = true;
            for(const auto &call: program.calls)
                for(auto [param, slot]: call.bindings)
                {
                    auto effects = parameter_effects(call, param, analysis);
                    facts[slot].may_write |= effects.may_write;
                    facts[slot].may_escape |= effects.may_escape;
                }
            bool changed = false;
            for(auto [param, slot]: program.outputs)
            {
                auto &out = summary.parameters.at(param);
                auto before = out;
                out.may_write |= facts[slot].may_write;
                out.may_escape |= facts[slot].may_escape;
                changed |= before != out;
            }
            return changed;
        }

        Freshness substitute(const Freshness &value, const EffectCall &call,
                             const State &before)
        {
            if(value.unknown)
                return {};
            Freshness result{false, {}};
            for(auto input: value.dependencies)
            {
                auto it = call.inputs.find(input);
                if(it == call.inputs.end())
                    return {};
                result.join(before[it->second]);
            }
            return result;
        }

        void apply_call(const EffectCall &call, State &state,
                        const SafepointAnalysis &analysis)
        {
            const auto *callee =
                call.callee ? &analysis.effects(*call.callee) : nullptr;
            const bool safepoint = callee && callee->may_safepoint;
            if(!safepoint && call.bindings.empty() && !call.result)
                return;

            // All postconditions refer to the same pre-call state.
            std::map<StorageId, Freshness> writes;
            for(auto [param, slot]: call.bindings)
            {
                auto effects = parameter_effects(call, param, analysis);
                if(!safepoint && !effects.may_write && !effects.may_escape)
                    continue;
                Freshness value;
                if(callee && !effects.may_escape)
                    if(auto it = callee->outputs.find(param);
                       it != callee->outputs.end())
                        value = substitute(it->second, call, state);
                auto [it, unique] = writes.try_emplace(slot, value);
                if(!unique)
                    it->second = {};
            }
            if(call.result)
            {
                auto value =
                    safepoint ? Freshness{} : state[EffectProgram::prefix];
                if(callee && callee->result)
                    value = substitute(*callee->result, call, state);
                writes[*call.result] = value;
            }
            if(safepoint)
            {
                state.assign(state.size(), Freshness{});
                state[EffectProgram::fresh] = {false, {}};
            }
            for(auto &[slot, value]: writes)
                state[slot] = std::move(value);
        }

        State evaluate(const EffectProgram &program,
                       const SafepointAnalysis &analysis)
        {
            std::vector<State> inputs(program.blocks.size());
            auto &entry = inputs[program.entry];
            entry.resize(program.size);
            entry[EffectProgram::fresh] = {false, {}};
            entry[EffectProgram::prefix] = {false, {}};
            for(auto [param, slot]: program.inputs)
                entry[slot] = {false, {param}};
            for(auto [param, slot]: program.outputs)
                entry[slot] = {false, {param}};

            // An escaped address can be used after any later reload.
            auto unknown = program.escapes;
            for(const auto &call: program.calls)
                for(auto [param, slot]: call.bindings)
                    if(parameter_effects(call, param, analysis).may_escape)
                        unknown.insert(slot);
            // A sibling may invalidate a copy or change what it reads.
            // In either case the single CFG order cannot prove freshness.
            for(const auto &snapshot: program.snapshots)
                for(auto index: snapshot.sibling_calls)
                {
                    const auto &call = program.calls[index];
                    if(call.callee && analysis.may_safepoint(*call.callee))
                        unknown.insert(snapshot.target);
                    for(auto [param, slot]: call.bindings)
                        if(slot == snapshot.source &&
                           parameter_effects(call, param, analysis).may_write)
                            unknown.insert(snapshot.target);
                }
            for(auto slot: unknown)
                entry[slot] = {};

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
                    for(auto slot: unknown)
                        state[slot] = {};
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
            return std::move(inputs[program.exit]);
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

        // Only a change in a callee requires re-evaluating its callers.
        std::vector<bool> queued(graph.size());
        auto enqueue = [&](FunctionId id) {
            if(!queued[id] && graph.programs().contains(id))
            {
                queued[id] = true;
                pending.push(id);
            }
        };
        auto solve = [&](auto evaluate_function) {
            for(const auto &[id, programs]: graph.programs())
                enqueue(id);
            while(!pending.empty())
            {
                auto id = pending.front();
                pending.pop();
                queued[id] = false;
                if(evaluate_function(id))
                    for(const auto &edge: graph.callers(id))
                        enqueue(edge.caller);
            }
        };

        for(const auto &[id, programs]: graph.programs())
            for(const auto &program: programs)
            {
                for(auto [param, slot]: program.outputs)
                    effects_[id].parameters.try_emplace(param);
                if(program.result)
                    effects_[id].result.emplace();
            }
        solve([&](FunctionId id) {
            bool changed = false;
            for(const auto &program: graph.programs().at(id))
                changed |= propagate_writes(program, effects_[id], *this);
            return changed;
        });

        // Start with unknown results. Circular forwarding cannot establish
        // freshness without a return path that proves it independently.
        solve([&](FunctionId id) {
            std::map<ParameterSlot, Freshness> outputs;
            std::optional<Freshness> result;
            for(const auto &program: graph.programs().at(id))
            {
                auto exit = evaluate(program, *this);
                auto at_exit = [&](StorageId slot) {
                    return exit.empty() ? Freshness{} : exit[slot];
                };
                for(auto [param, slot]: program.outputs)
                {
                    auto value = at_exit(slot);
                    auto [it, inserted] = outputs.try_emplace(param, value);
                    if(!inserted)
                        it->second.join(value);
                }
                if(program.result)
                {
                    auto value = at_exit(*program.result);
                    if(result)
                        result->join(value);
                    else
                        result = value;
                }
            }
            auto &summary = effects_[id];
            if(outputs == summary.outputs && result == summary.result)
                return false;
            summary.outputs = std::move(outputs);
            summary.result = std::move(result);
            return true;
        });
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
