#include "compiler/codegen_scope_analysis.h"

#include "builtin_types/str.h"
#include "bytecode/code_object.h"
#include "object_model/typed_value.h"
#include <cassert>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace cl
{
    namespace
    {
        TValue<String> ast_string_constant(Value value)
        {
            return TValue<String>::from_value_assumed(value);
        }

        AstChildren signature_parameter_nodes(const AstVector &av,
                                              int32_t signature_idx)
        {
            if(av.kinds[signature_idx].node_kind !=
               AstNodeKind::PARAMETER_SIGNATURE)
            {
                return av.children[signature_idx];
            }

            AstChildren result;
            for(int32_t group_idx: av.children[signature_idx])
            {
                for(int32_t param_idx: av.children[group_idx])
                {
                    result.push_back(param_idx);
                }
            }
            return result;
        }

        AstChildren function_default_nodes(const AstVector &av,
                                           int32_t signature_idx)
        {
            AstChildren defaults;
            for(int32_t parameter_idx:
                signature_parameter_nodes(av, signature_idx))
            {
                for(int32_t default_idx: av.children[parameter_idx])
                {
                    defaults.push_back(default_idx);
                }
            }
            return defaults;
        }

        struct StringNameHash
        {
            size_t operator()(TValue<String> name) const
            {
                return size_t(string_hash(name));
            }
        };

        struct StringNameEq
        {
            bool operator()(TValue<String> left, TValue<String> right) const
            {
                return string_eq(left, right);
            }
        };

        struct FlowState
        {
            std::vector<Presence> local_presence;
            std::vector<bool> may_be_entry_value;
            bool reachable = true;
        };

        struct FlowSummary
        {
            std::optional<FlowState> fallthrough;
            std::vector<FlowState> breaks;
            std::vector<FlowState> continues;
        };

        struct LocalTouches
        {
            std::vector<bool> assigned;
            std::vector<bool> deleted;
        };

        struct AnalysisState
        {
            AnalysisState(CodegenMode mode, AnalysisState *parent)
                : parent(parent)
            {
                result.mode = mode;
            }

            AnalysisState *parent;
            ScopeAnalysis result;
            std::vector<bool> expression_assigned_bindings;
            std::unordered_map<TValue<String>, int32_t, StringNameHash,
                               StringNameEq>
                binding_indices;
        };

        enum class DeclarationKind
        {
            None,
            Global,
            Nonlocal,
        };

        struct DeclarationFacts
        {
            std::vector<std::pair<Value, DeclarationKind>> directives;
            std::vector<Value> referenced_names;
        };

        struct DeclarationState
        {
            struct NameState
            {
                bool parameter = false;
                bool used = false;
                bool assigned = false;
                bool annotated = false;
                DeclarationKind declaration = DeclarationKind::None;
            };

            CodegenMode mode;
            std::unordered_map<TValue<String>, NameState, StringNameHash,
                               StringNameEq>
                names;
            DeclarationFacts facts;
        };

        class ScopeAnalyzer
        {
        public:
            explicit ScopeAnalyzer(ThreadState *thread, const AstVector &_av)
                : thread(thread), av(_av), compilation(_av.size())
            {
            }

            Expected<CompilationScopeAnalysis> run()
            {
                CL_TRY(analyze_scope(av.root_node, CodegenMode::Module, {},
                                     nullptr, {}));
                return Expected<CompilationScopeAnalysis>::ok(
                    std::move(compilation));
            }

        private:
            ThreadState *const thread;
            const AstVector &av;
            CompilationScopeAnalysis compilation;

            std::wstring child_qualname(const AnalysisState &parent,
                                        int32_t definition_idx) const
            {
                std::wstring_view name = L"<lambda>";
                if(av.kinds[definition_idx].node_kind !=
                   AstNodeKind::EXPRESSION_LAMBDA)
                {
                    Value identifier = av.constants[definition_idx];
                    name = string_view(ast_string_constant(identifier));
                    // Named definitions have already been collected. Only an
                    // explicit global directive gives one a global binding
                    // here.
                    const BindingInfo *binding =
                        find_binding(parent, identifier);
                    if(binding != nullptr &&
                       binding->scope == BindingScope::Global)
                    {
                        return std::wstring(name);
                    }
                }
                if(parent.result.mode == CodegenMode::Module)
                {
                    return std::wstring(name);
                }
                std::wstring result = parent.result.lexical_qualname;
                result += parent.result.mode == CodegenMode::Function
                              ? L".<locals>."
                              : L".";
                result += name;
                return result;
            }

            Expected<void> analyze_scope(int32_t body_idx, CodegenMode mode,
                                         const AstChildren &param_children,
                                         AnalysisState *parent,
                                         std::wstring lexical_qualname)
            {
                AnalysisState analysis(mode, parent);
                analysis.result.lexical_qualname = std::move(lexical_qualname);
                auto declarations = CL_TRY(
                    validate_declarations(mode, body_idx, param_children));
                for(auto [name, kind]: declarations.directives)
                {
                    if(kind == DeclarationKind::Global)
                    {
                        ensure_global_binding(analysis, name);
                    }
                }
                if(mode == CodegenMode::Function)
                {
                    for(int32_t param_idx: param_children)
                    {
                        ensure_local_binding(analysis, av.constants[param_idx],
                                             Presence::Present);
                    }
                }
                size_t parameter_binding_end = analysis.result.bindings.size();
                for(auto [name, kind]: declarations.directives)
                {
                    if(kind == DeclarationKind::Nonlocal)
                    {
                        CL_TRY(resolve_capture(analysis, name,
                                               DeclarationKind::Nonlocal));
                    }
                }
                collect_code_object_bindings(analysis, body_idx);
                for(Value name: declarations.referenced_names)
                {
                    CL_TRY(resolve_capture(analysis, name));
                }
                for(int32_t definition_idx: analysis.result.child_definitions)
                {
                    const auto &children = av.children[definition_idx];
                    if(av.kinds[definition_idx].node_kind ==
                       AstNodeKind::STATEMENT_CLASS_DEF)
                    {
                        CL_TRY(analyze_scope(
                            children[1], CodegenMode::Class, {}, &analysis,
                            child_qualname(analysis, definition_idx)));
                    }
                    else
                    {
                        CL_TRY(analyze_scope(
                            children[1], CodegenMode::Function,
                            signature_parameter_nodes(av, children[0]),
                            &analysis,
                            child_qualname(analysis, definition_idx)));
                    }
                }
                assign_slots(analysis, parameter_binding_end,
                             uint32_t(param_children.size()));
                FlowState state = initial_flow_state(analysis.result);
                analyze_flow_node(analysis, body_idx, state);
                [[maybe_unused]] auto result =
                    compilation.scopes_by_body.emplace(
                        body_idx, std::move(analysis.result));
                assert(result.second);
                return Expected<void>::ok();
            }

            uint32_t forward_capture(AnalysisState &analysis,
                                     AnalysisState &owner, Value name,
                                     uint32_t owner_index)
            {
                if(&analysis == &owner)
                {
                    return owner_index;
                }
                uint32_t parent_index =
                    forward_capture(*analysis.parent, owner, name, owner_index);
                uint32_t index = uint32_t(analysis.result.bindings.size());
                analysis.result.bindings.push_back(
                    BindingInfo{name, BindingScope::Free, 0, Presence::Maybe});
                analysis.binding_indices.emplace(ast_string_constant(name),
                                                 int32_t(index));
                analysis.result.free_bindings.push_back({index, parent_index});
                return index;
            }

            Expected<void>
            resolve_capture(AnalysisState &analysis, Value name,
                            DeclarationKind declaration = DeclarationKind::None)
            {
                if(declaration == DeclarationKind::Nonlocal &&
                   analysis.result.mode == CodegenMode::Module)
                {
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError",
                        L"nonlocal declaration not allowed at module level");
                }
                if(find_binding_idx(analysis, name) >= 0)
                {
                    return Expected<void>::ok();
                }
                bool crosses_class = analysis.result.mode == CodegenMode::Class;
                for(AnalysisState *owner = analysis.parent; owner != nullptr;
                    owner = owner->parent)
                {
                    if(owner->result.mode == CodegenMode::Class)
                    {
                        crosses_class = true;
                        continue;
                    }
                    if(owner->result.mode != CodegenMode::Function)
                    {
                        break;
                    }
                    int32_t index = find_binding_idx(*owner, name);
                    if(index < 0)
                    {
                        continue;
                    }
                    BindingInfo &binding = owner->result.bindings[index];
                    if(binding.scope == BindingScope::Global)
                    {
                        break;
                    }
                    if(crosses_class)
                    {
                        return Expected<void>::raise_exception(
                            thread, L"SyntaxError",
                            L"closures across class bodies are not supported");
                    }
                    if(binding.scope == BindingScope::Local)
                    {
                        binding.scope = BindingScope::Cell;
                    }
                    forward_capture(analysis, *owner, name, uint32_t(index));
                    return Expected<void>::ok();
                }
                if(declaration == DeclarationKind::Nonlocal)
                {
                    std::wstring message = L"no binding for nonlocal ";
                    message += quoted_name(name);
                    message += L" found";
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError", message.c_str());
                }
                return Expected<void>::ok();
            }

            static void assign_slots(AnalysisState &analysis,
                                     size_t parameter_binding_end,
                                     uint32_t n_parameters)
            {
                ScopeAnalysis &scope = analysis.result;
                if(scope.mode == CodegenMode::Module)
                {
                    return;
                }

                uint32_t next_slot = 0;
                auto assign = [&](uint32_t index) {
                    scope.bindings[index].local_slot_idx = next_slot++;
                    scope.named_bindings_in_slot_order.push_back(index);
                };
                for(size_t idx = 0; idx < parameter_binding_end; ++idx)
                {
                    BindingScope kind = scope.bindings[idx].scope;
                    if(kind == BindingScope::Local ||
                       kind == BindingScope::Cell)
                    {
                        assign(uint32_t(idx));
                    }
                }
                if(scope.mode == CodegenMode::Class)
                {
                    n_parameters = ClassBodyParameterCount;
                    next_slot = n_parameters;
                }
                next_slot += round_up_to_abi_alignment(n_parameters) -
                             n_parameters + FrameHeaderSize;
                for(const auto &free: scope.free_bindings)
                {
                    assign(free.binding_index);
                }
                for(size_t idx = parameter_binding_end;
                    idx < scope.bindings.size(); ++idx)
                {
                    BindingScope kind = scope.bindings[idx].scope;
                    if(kind == BindingScope::Local ||
                       kind == BindingScope::Cell)
                    {
                        assign(uint32_t(idx));
                    }
                }
                scope.n_slots = next_slot;
                scope.expression_assigned_locals.resize(next_slot, false);
                for(size_t idx = 0;
                    idx < analysis.expression_assigned_bindings.size(); ++idx)
                {
                    if(analysis.expression_assigned_bindings[idx])
                    {
                        scope.expression_assigned_locals[scope.bindings[idx]
                                                             .local_slot_idx] =
                            true;
                    }
                }
            }

            static bool handler_has_type(AstChildren handler_children)
            {
                return handler_children.size() >= 2;
            }

            static bool handler_has_name(AstChildren handler_children)
            {
                return handler_children.size() == 3;
            }

            static int32_t handler_type_idx(AstChildren handler_children)
            {
                assert(handler_has_type(handler_children));
                return handler_children[0];
            }

            static int32_t handler_name_idx(AstChildren handler_children)
            {
                assert(handler_has_name(handler_children));
                return handler_children[1];
            }

            static int32_t handler_body_idx(AstChildren handler_children)
            {
                return handler_children.back();
            }

            bool try_has_finally(AstChildren try_children) const
            {
                return try_children.size() >= 2 &&
                       av.kinds[try_children.back()].node_kind ==
                           AstNodeKind::STATEMENT_FINALLY_HANDLER;
            }

            int32_t try_finally_body_idx(AstChildren try_children) const
            {
                assert(try_has_finally(try_children));
                AstChildren finally_children = av.children[try_children.back()];
                assert(finally_children.size() == 1);
                return finally_children[0];
            }

            bool try_has_else(AstChildren try_children,
                              size_t end_child_offset) const
            {
                return end_child_offset >= 2 &&
                       av.kinds[try_children[end_child_offset - 1]].node_kind ==
                           AstNodeKind::STATEMENT_ELSE_HANDLER;
            }

            int32_t try_else_body_idx(AstChildren try_children,
                                      size_t end_child_offset) const
            {
                assert(try_has_else(try_children, end_child_offset));
                AstChildren else_children =
                    av.children[try_children[end_child_offset - 1]];
                assert(else_children.size() == 1);
                return else_children[0];
            }

            static Presence merge_presence(Presence left, Presence right)
            {
                if(left == right)
                {
                    return left;
                }
                return Presence::Maybe;
            }

            int32_t find_binding_idx(const AnalysisState &analysis,
                                     Value name) const
            {
                auto binding_iter =
                    analysis.binding_indices.find(ast_string_constant(name));
                if(binding_iter == analysis.binding_indices.end())
                {
                    return -1;
                }
                return binding_iter->second;
            }

            BindingInfo *find_binding(AnalysisState &analysis, Value name)
            {
                int32_t idx = find_binding_idx(analysis, name);
                if(idx < 0)
                {
                    return nullptr;
                }
                return &analysis.result.bindings[idx];
            }

            const BindingInfo *find_binding(const AnalysisState &analysis,
                                            Value name) const
            {
                int32_t idx = find_binding_idx(analysis, name);
                if(idx < 0)
                {
                    return nullptr;
                }
                return &analysis.result.bindings[idx];
            }

            BindingInfo &
            ensure_local_binding(AnalysisState &analysis, Value name,
                                 Presence initial_presence = Presence::Missing)
            {
                if(BindingInfo *binding = find_binding(analysis, name))
                {
                    if(initial_presence == Presence::Present)
                    {
                        binding->initial_presence = Presence::Present;
                    }
                    return *binding;
                }

                int32_t binding_idx = int32_t(analysis.result.bindings.size());
                analysis.result.bindings.push_back(BindingInfo{
                    name, BindingScope::Local, 0, initial_presence, false});
                analysis.binding_indices[ast_string_constant(name)] =
                    binding_idx;
                return analysis.result.bindings.back();
            }

            BindingInfo *
            ensure_binding(AnalysisState &analysis, Value name,
                           Presence initial_presence = Presence::Missing)
            {
                if(analysis.result.mode == CodegenMode::Module)
                {
                    return nullptr;
                }
                return &ensure_local_binding(analysis, name, initial_presence);
            }

            BindingInfo &ensure_global_binding(AnalysisState &analysis,
                                               Value name)
            {
                if(BindingInfo *binding = find_binding(analysis, name))
                {
                    binding->scope = BindingScope::Global;
                    binding->initial_presence = Presence::Maybe;
                    binding->needs_entry_clear = false;
                    return *binding;
                }

                int32_t binding_idx = int32_t(analysis.result.bindings.size());
                analysis.result.bindings.push_back(BindingInfo{
                    name, BindingScope::Global, 0, Presence::Maybe, false});
                analysis.binding_indices[ast_string_constant(name)] =
                    binding_idx;
                return analysis.result.bindings.back();
            }

            BindingInfo binding_for_name(const AnalysisState &analysis,
                                         Value name) const
            {
                if(const BindingInfo *binding = find_binding(analysis, name))
                {
                    return *binding;
                }
                return BindingInfo{name, BindingScope::Global, 0,
                                   Presence::Maybe, false};
            }

            NameAccessAnalysis make_access(AnalysisState &analysis, Value name,
                                           const FlowState &state,
                                           bool checks_presence)
            {
                BindingInfo binding = binding_for_name(analysis, name);
                if(binding.scope == BindingScope::Cell ||
                   binding.scope == BindingScope::Free)
                {
                    return NameAccessAnalysis{binding.scope, Presence::Maybe,
                                              binding.local_slot_idx};
                }
                if(binding.scope == BindingScope::Local)
                {
                    int32_t binding_idx = find_binding_idx(analysis, name);
                    assert(binding_idx >= 0);
                    // Unreachable annotations must not change entry storage,
                    // and initially bound slots already contain valid values.
                    if(checks_presence && state.reachable &&
                       binding.initial_presence != Presence::Present &&
                       state.local_presence[size_t(binding_idx)] !=
                           Presence::Present &&
                       state.may_be_entry_value[size_t(binding_idx)])
                    {
                        analysis.result.bindings[size_t(binding_idx)]
                            .needs_entry_clear = true;
                    }
                    return NameAccessAnalysis{
                        BindingScope::Local,
                        state.local_presence[size_t(binding_idx)],
                        binding.local_slot_idx};
                }

                return NameAccessAnalysis{BindingScope::Global, Presence::Maybe,
                                          0};
            }

            void mark_local_presence(AnalysisState &analysis, FlowState &state,
                                     Value name, Presence presence)
            {
                int32_t binding_idx = find_binding_idx(analysis, name);
                if(binding_idx < 0 ||
                   analysis.result.bindings[size_t(binding_idx)].scope !=
                       BindingScope::Local)
                {
                    return;
                }
                state.local_presence[size_t(binding_idx)] = presence;
                state.may_be_entry_value[size_t(binding_idx)] = false;
            }

            DeclarationState::NameState &
            declaration_name_state(DeclarationState &state, Value name)
            {
                return state.names[ast_string_constant(name)];
            }

            static std::wstring quoted_name(Value name)
            {
                const String *string = ast_string_constant(name).extract();
                return L"'" +
                       std::wstring(string->data,
                                    size_t(string->count.extract())) +
                       L"'";
            }

            Expected<void> nonlocal_annotation_error(Value name)
            {
                std::wstring message = L"annotated name " + quoted_name(name) +
                                       L" can't be nonlocal";
                return Expected<void>::raise_exception(thread, L"SyntaxError",
                                                       message.c_str());
            }

            void mark_declaration_use(DeclarationState &state, Value name)
            {
                auto &entry = declaration_name_state(state, name);
                if(!entry.used)
                {
                    entry.used = true;
                    state.facts.referenced_names.push_back(name);
                }
            }

            void mark_declaration_assignment(DeclarationState &state,
                                             Value name)
            {
                declaration_name_state(state, name).assigned = true;
            }

            Expected<void> mark_declaration_annotation(DeclarationState &state,
                                                       Value name)
            {
                DeclarationState::NameState &entry =
                    declaration_name_state(state, name);
                if(entry.declaration == DeclarationKind::Nonlocal)
                {
                    return nonlocal_annotation_error(name);
                }
                if(entry.declaration == DeclarationKind::Global &&
                   state.mode == CodegenMode::Function)
                {
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError",
                        L"annotated name can't be global");
                }
                entry.annotated = true;
                return Expected<void>::ok();
            }

            Expected<void> declare_name(DeclarationState &state, Value name,
                                        DeclarationKind kind)
            {
                DeclarationState::NameState &entry =
                    declaration_name_state(state, name);
                bool nonlocal = kind == DeclarationKind::Nonlocal;
                auto named_error = [&](const wchar_t *suffix) {
                    std::wstring message =
                        L"name " + quoted_name(name) + suffix;
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError", message.c_str());
                };
                if(entry.parameter)
                {
                    if(nonlocal)
                    {
                        return named_error(L" is parameter and nonlocal");
                    }
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError",
                        L"name is parameter and global");
                }
                if(nonlocal && entry.used)
                {
                    return named_error(
                        L" is used prior to nonlocal declaration");
                }
                if(entry.annotated)
                {
                    if(nonlocal)
                    {
                        return nonlocal_annotation_error(name);
                    }
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError",
                        L"annotated name can't be global");
                }
                if(entry.assigned)
                {
                    if(nonlocal)
                    {
                        return named_error(
                            L" is assigned to before nonlocal declaration");
                    }
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError",
                        L"name is assigned to before global declaration");
                }
                if(entry.used)
                {
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError",
                        L"name is used prior to global declaration");
                }
                if(entry.declaration != DeclarationKind::None &&
                   entry.declaration != kind)
                {
                    return named_error(L" is nonlocal and global");
                }
                if(entry.declaration == DeclarationKind::None)
                {
                    entry.declaration = kind;
                    state.facts.directives.emplace_back(name, kind);
                }
                return Expected<void>::ok();
            }

            Expected<void>
            validate_declaration_expression(DeclarationState &state,
                                            int32_t node_idx)
            {
                AstKind kind = av.kinds[node_idx];
                const AstChildren &children = av.children[node_idx];

                switch(kind.node_kind)
                {
                    case AstNodeKind::EXPRESSION_VARIABLE_REFERENCE:
                        mark_declaration_use(state, av.constants[node_idx]);
                        return Expected<void>::ok();

                    case AstNodeKind::EXPRESSION_ASSIGN:
                        CL_TRY(validate_declaration_expression(state,
                                                               children[1]));
                        mark_declaration_assignment(state,
                                                    av.constants[children[0]]);
                        return Expected<void>::ok();

                    case AstNodeKind::EXPRESSION_ATTRIBUTE:
                        return validate_declaration_expression(state,
                                                               children[0]);

                    case AstNodeKind::EXPRESSION_LAMBDA:
                        for(int32_t default_idx:
                            function_default_nodes(av, children[0]))
                        {
                            CL_TRY(validate_declaration_expression(
                                state, default_idx));
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::EXPRESSION_SLICE:
                        for(int32_t child_idx: children)
                        {
                            if(child_idx >= 0)
                            {
                                CL_TRY(validate_declaration_expression(
                                    state, child_idx));
                            }
                        }
                        return Expected<void>::ok();

                    default:
                        for(int32_t child_idx: children)
                        {
                            CL_TRY(validate_declaration_expression(state,
                                                                   child_idx));
                        }
                        return Expected<void>::ok();
                }
            }

            Expected<void>
            validate_declaration_assignment_target(DeclarationState &state,
                                                   int32_t target_idx)
            {
                AstKind target_kind = av.kinds[target_idx];
                const AstChildren &target_children = av.children[target_idx];

                if(target_kind.node_kind ==
                   AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                {
                    mark_declaration_assignment(state,
                                                av.constants[target_idx]);
                    return Expected<void>::ok();
                }

                if(target_kind.node_kind == AstNodeKind::EXPRESSION_ATTRIBUTE)
                {
                    return validate_declaration_expression(state,
                                                           target_children[0]);
                }

                if(target_kind.node_kind == AstNodeKind::EXPRESSION_BINARY &&
                   target_kind.operator_kind == AstOperatorKind::SUBSCRIPT)
                {
                    CL_TRY(validate_declaration_expression(state,
                                                           target_children[0]));
                    return validate_declaration_expression(state,
                                                           target_children[1]);
                }

                return validate_declaration_expression(state, target_idx);
            }

            Expected<void>
            validate_declarations_in_node(DeclarationState &state,
                                          int32_t node_idx)
            {
                AstKind kind = av.kinds[node_idx];
                const AstChildren &children = av.children[node_idx];

                switch(kind.node_kind)
                {
                    case AstNodeKind::STATEMENT_GLOBAL:
                    case AstNodeKind::STATEMENT_NONLOCAL:
                        {
                            DeclarationKind declaration =
                                kind.node_kind == AstNodeKind::STATEMENT_GLOBAL
                                    ? DeclarationKind::Global
                                    : DeclarationKind::Nonlocal;
                            for(int32_t name_idx: children)
                            {
                                CL_TRY(declare_name(state,
                                                    av.constants[name_idx],
                                                    declaration));
                            }
                            return Expected<void>::ok();
                        }

                    case AstNodeKind::STATEMENT_FUNCTION_DEF:
                        {
                            for(int32_t decorator:
                                av.definition_decorators(node_idx))
                            {
                                CL_TRY(validate_declaration_expression(
                                    state, decorator));
                            }
                            for(int32_t default_idx:
                                function_default_nodes(av, children[0]))
                            {
                                CL_TRY(validate_declaration_expression(
                                    state, default_idx));
                            }
                            mark_declaration_assignment(state,
                                                        av.constants[node_idx]);
                            return Expected<void>::ok();
                        }

                    case AstNodeKind::STATEMENT_CLASS_DEF:
                        for(int32_t decorator:
                            av.definition_decorators(node_idx))
                        {
                            CL_TRY(validate_declaration_expression(state,
                                                                   decorator));
                        }
                        for(int32_t base_idx: av.children[children[0]])
                        {
                            CL_TRY(validate_declaration_expression(state,
                                                                   base_idx));
                        }
                        mark_declaration_assignment(state,
                                                    av.constants[node_idx]);
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_IMPORT:
                        for(int32_t alias_idx: children)
                        {
                            mark_declaration_assignment(
                                state, av.constants[av.children[alias_idx][0]]);
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_IMPORT_FROM:
                        for(size_t child_offset = 1;
                            child_offset < children.size(); ++child_offset)
                        {
                            int32_t alias_idx = children[child_offset];
                            if(av.kinds[alias_idx].node_kind ==
                               AstNodeKind::IMPORT_STAR)
                            {
                                continue;
                            }
                            mark_declaration_assignment(
                                state, av.constants[av.children[alias_idx][0]]);
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_ASSIGN:
                    case AstNodeKind::EXPRESSION_ASSIGN:
                        {
                            int32_t lhs_idx = children[0];
                            if(kind.operator_kind != AstOperatorKind::NOP)
                            {
                                CL_TRY(validate_declaration_assignment_target(
                                    state, lhs_idx));
                            }
                            CL_TRY(validate_declaration_expression(
                                state, children[1]));
                            if(kind.operator_kind == AstOperatorKind::NOP)
                            {
                                CL_TRY(validate_declaration_assignment_target(
                                    state, lhs_idx));
                            }
                            return Expected<void>::ok();
                        }

                    case AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE:
                    case AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE:
                        if(av.kinds[children[0]].node_kind ==
                           AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            Value name = av.constants[children[0]];
                            if(kind.node_kind ==
                               AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE)
                            {
                                CL_TRY(
                                    mark_declaration_annotation(state, name));
                            }
                            else if(children.size() == 3)
                            {
                                mark_declaration_assignment(state, name);
                            }
                        }
                        else
                        {
                            CL_TRY(validate_declaration_assignment_target(
                                state, children[0]));
                        }
                        if(children.size() == 3)
                        {
                            CL_TRY(validate_declaration_expression(
                                state, children[2]));
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_DEL:
                        for(int32_t target_idx: children)
                        {
                            CL_TRY(validate_declaration_assignment_target(
                                state, target_idx));
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_FOR:
                        CL_TRY(validate_declaration_expression(state,
                                                               children[1]));
                        CL_TRY(validate_declaration_assignment_target(
                            state, children[0]));
                        CL_TRY(
                            validate_declarations_in_node(state, children[2]));
                        if(children.size() == 4)
                        {
                            CL_TRY(validate_declarations_in_node(state,
                                                                 children[3]));
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_WITH:
                        for(size_t child_offset = 0;
                            child_offset + 1 < children.size(); ++child_offset)
                        {
                            CL_TRY(validate_declarations_in_node(
                                state, children[child_offset]));
                        }
                        return validate_declarations_in_node(state,
                                                             children.back());

                    case AstNodeKind::WITH_ITEM:
                        CL_TRY(validate_declaration_expression(state,
                                                               children[0]));
                        if(children.size() == 2)
                        {
                            CL_TRY(validate_declaration_assignment_target(
                                state, children[1]));
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_EXCEPT_HANDLER:
                        if(handler_has_type(children))
                        {
                            CL_TRY(validate_declaration_expression(
                                state, handler_type_idx(children)));
                        }
                        if(handler_has_name(children))
                        {
                            CL_TRY(validate_declaration_assignment_target(
                                state, handler_name_idx(children)));
                        }
                        return validate_declarations_in_node(
                            state, handler_body_idx(children));

                    case AstNodeKind::STATEMENT_SEQUENCE:
                        for(int32_t child_idx: children)
                        {
                            CL_TRY(validate_declarations_in_node(state,
                                                                 child_idx));
                        }
                        return Expected<void>::ok();

                    case AstNodeKind::STATEMENT_BREAK:
                    case AstNodeKind::STATEMENT_CONTINUE:
                        return Expected<void>::ok();

                    default:
                        if(is_expression(kind.node_kind))
                        {
                            return validate_declaration_expression(state,
                                                                   node_idx);
                        }
                        for(int32_t child_idx: children)
                        {
                            CL_TRY(validate_declarations_in_node(state,
                                                                 child_idx));
                        }
                        return Expected<void>::ok();
                }
            }

            Expected<DeclarationFacts>
            validate_declarations(CodegenMode mode, int32_t body_idx,
                                  AstChildren param_children)
            {
                DeclarationState state{mode, {}, {}};
                if(mode == CodegenMode::Function)
                {
                    for(int32_t param_idx: param_children)
                    {
                        declaration_name_state(state, av.constants[param_idx])
                            .parameter = true;
                    }
                }

                CL_TRY(validate_declarations_in_node(state, body_idx));
                return Expected<DeclarationFacts>::ok(std::move(state.facts));
            }

            void collect_code_object_bindings(AnalysisState &analysis,
                                              int32_t node_idx)
            {
                AstKind kind = av.kinds[node_idx];
                AstChildren children = av.children[node_idx];

                switch(kind.node_kind)
                {
                    case AstNodeKind::STATEMENT_GLOBAL:
                    case AstNodeKind::STATEMENT_NONLOCAL:
                        return;

                    case AstNodeKind::STATEMENT_FUNCTION_DEF:
                        for(int32_t decorator:
                            av.definition_decorators(node_idx))
                        {
                            collect_code_object_bindings(analysis, decorator);
                        }
                        for(int32_t default_idx:
                            function_default_nodes(av, children[0]))
                        {
                            collect_code_object_bindings(analysis, default_idx);
                        }
                        ensure_binding(analysis, av.constants[node_idx]);
                        analysis.result.child_definitions.push_back(node_idx);
                        return;

                    case AstNodeKind::EXPRESSION_LAMBDA:
                        for(int32_t default_idx:
                            function_default_nodes(av, children[0]))
                        {
                            collect_code_object_bindings(analysis, default_idx);
                        }
                        analysis.result.child_definitions.push_back(node_idx);
                        return;

                    case AstNodeKind::STATEMENT_CLASS_DEF:
                        for(int32_t decorator:
                            av.definition_decorators(node_idx))
                        {
                            collect_code_object_bindings(analysis, decorator);
                        }
                        collect_code_object_bindings(analysis, children[0]);
                        ensure_binding(analysis, av.constants[node_idx]);
                        analysis.result.child_definitions.push_back(node_idx);
                        return;

                    case AstNodeKind::STATEMENT_IMPORT:
                        for(int32_t alias_idx: children)
                        {
                            ensure_binding(
                                analysis,
                                av.constants[av.children[alias_idx][0]]);
                        }
                        return;

                    case AstNodeKind::STATEMENT_IMPORT_FROM:
                        for(size_t child_offset = 1;
                            child_offset < children.size(); ++child_offset)
                        {
                            int32_t alias_idx = children[child_offset];
                            if(av.kinds[alias_idx].node_kind ==
                               AstNodeKind::IMPORT_STAR)
                            {
                                continue;
                            }
                            ensure_binding(
                                analysis,
                                av.constants[av.children[alias_idx][0]]);
                        }
                        return;

                    case AstNodeKind::STATEMENT_ASSIGN:
                    case AstNodeKind::EXPRESSION_ASSIGN:
                        {
                            int32_t lhs_idx = children[0];
                            if(av.kinds[lhs_idx].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                BindingInfo *binding = ensure_binding(
                                    analysis, av.constants[lhs_idx]);
                                if(kind.node_kind ==
                                       AstNodeKind::EXPRESSION_ASSIGN &&
                                   binding != nullptr &&
                                   binding->scope == BindingScope::Local)
                                {
                                    auto &assigned =
                                        analysis.expression_assigned_bindings;
                                    size_t binding_idx =
                                        binding -
                                        analysis.result.bindings.data();
                                    if(assigned.size() <= binding_idx)
                                    {
                                        assigned.resize(binding_idx + 1, false);
                                    }
                                    assigned[binding_idx] = true;
                                }
                            }
                            break;
                        }

                    case AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE:
                    case AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE:
                        if((children.size() == 3 ||
                            (analysis.result.mode == CodegenMode::Function &&
                             kind.node_kind ==
                                 AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE)) &&
                           av.kinds[children[0]].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            ensure_binding(analysis, av.constants[children[0]]);
                        }
                        if(children.size() == 3)
                        {
                            collect_code_object_bindings(analysis, children[2]);
                        }
                        if(av.kinds[children[0]].node_kind !=
                           AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            collect_code_object_bindings(analysis, children[0]);
                        }
                        return;

                    case AstNodeKind::STATEMENT_DEL:
                        for(int32_t target_idx: children)
                        {
                            if(av.kinds[target_idx].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                ensure_binding(analysis,
                                               av.constants[target_idx]);
                            }
                        }
                        break;

                    case AstNodeKind::STATEMENT_BREAK:
                    case AstNodeKind::STATEMENT_CONTINUE:
                        return;

                    case AstNodeKind::STATEMENT_FOR:
                        {
                            int32_t target_idx = children[0];
                            if(av.kinds[target_idx].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                ensure_binding(analysis,
                                               av.constants[target_idx]);
                            }
                        }
                        break;

                    case AstNodeKind::WITH_ITEM:
                        if(children.size() == 2)
                        {
                            int32_t target_idx = children[1];
                            if(av.kinds[target_idx].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                ensure_binding(analysis,
                                               av.constants[target_idx]);
                            }
                        }
                        break;

                    case AstNodeKind::STATEMENT_EXCEPT_HANDLER:
                        if(handler_has_name(children))
                        {
                            int32_t name_idx = handler_name_idx(children);
                            ensure_binding(analysis, av.constants[name_idx]);
                        }
                        if(handler_has_type(children))
                        {
                            collect_code_object_bindings(
                                analysis, handler_type_idx(children));
                        }
                        collect_code_object_bindings(
                            analysis, handler_body_idx(children));
                        return;

                    default:
                        break;
                }

                for(int32_t child_idx: children)
                {
                    if(child_idx >= 0)
                    {
                        collect_code_object_bindings(analysis, child_idx);
                    }
                }
            }

            LocalTouches
            empty_local_touches(const AnalysisState &analysis) const
            {
                return LocalTouches{
                    std::vector<bool>(analysis.result.bindings.size(), false),
                    std::vector<bool>(analysis.result.bindings.size(), false)};
            }

            void merge_local_touches(LocalTouches &target,
                                     const LocalTouches &source) const
            {
                assert(target.assigned.size() == source.assigned.size());
                assert(target.deleted.size() == source.deleted.size());
                for(size_t idx = 0; idx < target.assigned.size(); ++idx)
                {
                    target.assigned[idx] =
                        target.assigned[idx] || source.assigned[idx];
                    target.deleted[idx] =
                        target.deleted[idx] || source.deleted[idx];
                }
            }

            void mark_touch_assigned(const AnalysisState &analysis,
                                     LocalTouches &touches, Value name) const
            {
                int32_t binding_idx = find_binding_idx(analysis, name);
                if(binding_idx >= 0 &&
                   analysis.result.bindings[size_t(binding_idx)].scope ==
                       BindingScope::Local)
                {
                    touches.assigned[size_t(binding_idx)] = true;
                }
            }

            void mark_touch_deleted(const AnalysisState &analysis,
                                    LocalTouches &touches, Value name) const
            {
                int32_t binding_idx = find_binding_idx(analysis, name);
                if(binding_idx >= 0 &&
                   analysis.result.bindings[size_t(binding_idx)].scope ==
                       BindingScope::Local)
                {
                    touches.deleted[size_t(binding_idx)] = true;
                }
            }

            LocalTouches collect_local_touches(const AnalysisState &analysis,
                                               int32_t node_idx) const
            {
                LocalTouches touches = empty_local_touches(analysis);
                collect_local_touches_into(analysis, node_idx, touches);
                return touches;
            }

            void collect_local_touches_into(const AnalysisState &analysis,
                                            int32_t node_idx,
                                            LocalTouches &touches) const
            {
                AstKind kind = av.kinds[node_idx];
                AstChildren children = av.children[node_idx];

                switch(kind.node_kind)
                {
                    case AstNodeKind::STATEMENT_FUNCTION_DEF:
                        for(int32_t decorator:
                            av.definition_decorators(node_idx))
                        {
                            collect_local_touches_into(analysis, decorator,
                                                       touches);
                        }
                        for(int32_t default_idx:
                            function_default_nodes(av, children[0]))
                        {
                            collect_local_touches_into(analysis, default_idx,
                                                       touches);
                        }
                        mark_touch_assigned(analysis, touches,
                                            av.constants[node_idx]);
                        return;

                    case AstNodeKind::EXPRESSION_LAMBDA:
                        for(int32_t default_idx:
                            function_default_nodes(av, children[0]))
                        {
                            collect_local_touches_into(analysis, default_idx,
                                                       touches);
                        }
                        return;

                    case AstNodeKind::STATEMENT_CLASS_DEF:
                        for(int32_t decorator:
                            av.definition_decorators(node_idx))
                        {
                            collect_local_touches_into(analysis, decorator,
                                                       touches);
                        }
                        collect_local_touches_into(analysis, children[0],
                                                   touches);
                        mark_touch_assigned(analysis, touches,
                                            av.constants[node_idx]);
                        return;

                    case AstNodeKind::STATEMENT_IMPORT:
                        for(int32_t alias_idx: children)
                        {
                            mark_touch_assigned(
                                analysis, touches,
                                av.constants[av.children[alias_idx][0]]);
                        }
                        return;

                    case AstNodeKind::STATEMENT_IMPORT_FROM:
                        for(size_t child_offset = 1;
                            child_offset < children.size(); ++child_offset)
                        {
                            int32_t alias_idx = children[child_offset];
                            if(av.kinds[alias_idx].node_kind ==
                               AstNodeKind::IMPORT_STAR)
                            {
                                continue;
                            }
                            mark_touch_assigned(
                                analysis, touches,
                                av.constants[av.children[alias_idx][0]]);
                        }
                        return;

                    case AstNodeKind::STATEMENT_ASSIGN:
                    case AstNodeKind::EXPRESSION_ASSIGN:
                        if(av.kinds[children[0]].node_kind ==
                           AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            mark_touch_assigned(analysis, touches,
                                                av.constants[children[0]]);
                        }
                        break;

                    case AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE:
                    case AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE:
                        if(children.size() == 3 &&
                           av.kinds[children[0]].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            mark_touch_assigned(analysis, touches,
                                                av.constants[children[0]]);
                        }
                        if(children.size() == 3)
                        {
                            collect_local_touches_into(analysis, children[2],
                                                       touches);
                        }
                        if(av.kinds[children[0]].node_kind !=
                           AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            collect_local_touches_into(analysis, children[0],
                                                       touches);
                        }
                        return;

                    case AstNodeKind::STATEMENT_DEL:
                        for(int32_t target_idx: children)
                        {
                            if(av.kinds[target_idx].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                mark_touch_deleted(analysis, touches,
                                                   av.constants[target_idx]);
                            }
                            else
                            {
                                collect_local_touches_into(analysis, target_idx,
                                                           touches);
                            }
                        }
                        return;

                    case AstNodeKind::STATEMENT_FOR:
                        if(av.kinds[children[0]].node_kind ==
                           AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            mark_touch_assigned(analysis, touches,
                                                av.constants[children[0]]);
                        }
                        break;

                    case AstNodeKind::WITH_ITEM:
                        if(children.size() == 2 &&
                           av.kinds[children[1]].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            mark_touch_assigned(analysis, touches,
                                                av.constants[children[1]]);
                        }
                        break;

                    case AstNodeKind::STATEMENT_EXCEPT_HANDLER:
                        if(handler_has_name(children))
                        {
                            mark_touch_assigned(
                                analysis, touches,
                                av.constants[handler_name_idx(children)]);
                        }
                        break;

                    case AstNodeKind::STATEMENT_BREAK:
                    case AstNodeKind::STATEMENT_CONTINUE:
                        return;

                    default:
                        break;
                }

                for(int32_t child_idx: children)
                {
                    if(child_idx >= 0)
                    {
                        collect_local_touches_into(analysis, child_idx,
                                                   touches);
                    }
                }
            }

            FlowState initial_flow_state(const ScopeAnalysis &analysis) const
            {
                FlowState state;
                state.local_presence.reserve(analysis.bindings.size());
                state.may_be_entry_value.reserve(analysis.bindings.size());
                for(const BindingInfo &binding: analysis.bindings)
                {
                    state.local_presence.push_back(binding.initial_presence);
                    state.may_be_entry_value.push_back(
                        binding.initial_presence != Presence::Present);
                }
                return state;
            }

            FlowState merge_flow_states(const FlowState &left,
                                        const FlowState &right) const
            {
                if(!left.reachable && right.reachable)
                {
                    return right;
                }
                if(left.reachable && !right.reachable)
                {
                    return left;
                }
                assert(left.local_presence.size() ==
                       right.local_presence.size());
                assert(left.may_be_entry_value.size() ==
                       right.may_be_entry_value.size());
                FlowState merged;
                merged.reachable = left.reachable || right.reachable;
                merged.local_presence.reserve(left.local_presence.size());
                merged.may_be_entry_value.reserve(
                    left.may_be_entry_value.size());
                for(size_t idx = 0; idx < left.local_presence.size(); ++idx)
                {
                    merged.local_presence.push_back(merge_presence(
                        left.local_presence[idx], right.local_presence[idx]));
                    merged.may_be_entry_value.push_back(
                        left.may_be_entry_value[idx] ||
                        right.may_be_entry_value[idx]);
                }
                return merged;
            }

            void request_gc_entry_clears(AnalysisState &analysis,
                                         const FlowState &joined) const
            {
                if(!joined.reachable ||
                   analysis.result.mode != CodegenMode::Function)
                {
                    return;
                }
                for(size_t idx = 0; idx < analysis.result.bindings.size();
                    ++idx)
                {
                    BindingInfo &binding = analysis.result.bindings[idx];
                    if(binding.scope == BindingScope::Local &&
                       binding.initial_presence != Presence::Present &&
                       joined.local_presence[idx] != Presence::Missing &&
                       joined.may_be_entry_value[idx])
                    {
                        // A bound value and untouched entry storage can meet
                        // here even without a later source-level local read.
                        // Clear storage in the prologue, not on either edge,
                        // and do not change the binding's semantic presence.
                        binding.needs_entry_clear = true;
                    }
                }
            }

            FlowState merge_normal_flow_states(AnalysisState &analysis,
                                               const FlowState &left,
                                               const FlowState &right) const
            {
                FlowState joined = merge_flow_states(left, right);
                if(left.reachable && right.reachable)
                {
                    request_gc_entry_clears(analysis, joined);
                }
                return joined;
            }

            void merge_normal_fallthrough(AnalysisState &analysis,
                                          std::optional<FlowState> &target,
                                          const FlowState &source) const
            {
                target =
                    target.has_value()
                        ? merge_normal_flow_states(analysis, *target, source)
                        : std::optional<FlowState>(source);
            }

            FlowState
            conservative_flow_state(const AnalysisState &analysis) const
            {
                FlowState state;
                state.reachable = false;
                state.local_presence.resize(analysis.result.bindings.size(),
                                            Presence::Maybe);
                state.may_be_entry_value.resize(analysis.result.bindings.size(),
                                                true);
                return state;
            }

            void mark_binding_maybe(FlowState &state, size_t binding_idx) const
            {
                state.local_presence[binding_idx] = Presence::Maybe;
            }

            void degrade_deleted_to_maybe(FlowState &state,
                                          const LocalTouches &touches,
                                          int32_t except_binding_idx = -1) const
            {
                for(size_t idx = 0; idx < touches.deleted.size(); ++idx)
                {
                    if(touches.deleted[idx] &&
                       int32_t(idx) != except_binding_idx)
                    {
                        mark_binding_maybe(state, idx);
                    }
                }
            }

            void degrade_touched_to_maybe(FlowState &state,
                                          const LocalTouches &touches) const
            {
                for(size_t idx = 0; idx < touches.assigned.size(); ++idx)
                {
                    if(touches.assigned[idx] || touches.deleted[idx])
                    {
                        mark_binding_maybe(state, idx);
                    }
                }
            }

            void apply_loop_exit_conservatism(FlowState &state,
                                              const LocalTouches &touches) const
            {
                for(size_t idx = 0; idx < touches.assigned.size(); ++idx)
                {
                    if(touches.deleted[idx])
                    {
                        mark_binding_maybe(state, idx);
                        continue;
                    }
                    if(touches.assigned[idx] &&
                       state.local_presence[idx] != Presence::Present)
                    {
                        mark_binding_maybe(state, idx);
                    }
                }
            }

            void merge_fallthrough(std::optional<FlowState> &target,
                                   const FlowState &source) const
            {
                target = target.has_value() ? merge_flow_states(*target, source)
                                            : std::optional<FlowState>(source);
            }

            void request_gc_loop_entry_clears(AnalysisState &analysis,
                                              FlowState entry,
                                              const LocalTouches &touches) const
            {
                // A later iteration may carry a bound value where the first
                // iteration still has untouched entry storage. Use a GC-only
                // summary: source-level presence facts must not change.
                apply_loop_exit_conservatism(entry, touches);
                request_gc_entry_clears(analysis, entry);
            }

            void append_abrupt_exits(FlowSummary &target,
                                     const FlowSummary &source) const
            {
                target.breaks.insert(target.breaks.end(), source.breaks.begin(),
                                     source.breaks.end());
                target.continues.insert(target.continues.end(),
                                        source.continues.begin(),
                                        source.continues.end());
            }

            void
            degrade_summary_touched_to_maybe(FlowSummary &summary,
                                             const LocalTouches &touches) const
            {
                if(summary.fallthrough.has_value())
                {
                    degrade_touched_to_maybe(*summary.fallthrough, touches);
                }
                for(FlowState &state: summary.breaks)
                {
                    degrade_touched_to_maybe(state, touches);
                }
                for(FlowState &state: summary.continues)
                {
                    degrade_touched_to_maybe(state, touches);
                }
            }

            void annotate_for_target_store(AnalysisState &analysis,
                                           int32_t target_idx, FlowState &state)
            {
                if(av.kinds[target_idx].node_kind ==
                   AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                {
                    compilation.stores[target_idx] = make_access(
                        analysis, av.constants[target_idx], state, false);
                    mark_local_presence(analysis, state,
                                        av.constants[target_idx],
                                        Presence::Present);
                }
                else
                {
                    analyze_child_as_expression(analysis, target_idx, state);
                }
            }

            FlowSummary fallthrough_summary(FlowState state) const
            {
                FlowSummary summary;
                summary.fallthrough = state;
                return summary;
            }

            FlowSummary analyze_sequence(AnalysisState &analysis,
                                         AstChildren children, FlowState state)
            {
                FlowSummary result;
                std::optional<FlowState> fallthrough = state;
                for(int32_t child_idx: children)
                {
                    bool reachable = fallthrough.has_value();
                    FlowState child_state =
                        reachable ? *fallthrough
                                  : conservative_flow_state(analysis);
                    FlowSummary child =
                        analyze_flow_node(analysis, child_idx, child_state);
                    if(reachable)
                    {
                        append_abrupt_exits(result, child);
                    }
                    fallthrough = reachable ? child.fallthrough
                                            : std::optional<FlowState>();
                }
                result.fallthrough = fallthrough;
                return result;
            }

            FlowSummary analyze_child_as_expression(AnalysisState &analysis,
                                                    int32_t node_idx,
                                                    FlowState &state)
            {
                FlowSummary summary =
                    analyze_flow_node(analysis, node_idx, state);
                state = summary.fallthrough.has_value()
                            ? *summary.fallthrough
                            : conservative_flow_state(analysis);
                return summary;
            }

            FlowSummary analyze_shortcutting_expression(AnalysisState &analysis,
                                                        AstChildren children,
                                                        FlowState state)
            {
                analyze_child_as_expression(analysis, children[0], state);
                FlowState rhs_state = state;
                analyze_child_as_expression(analysis, children[1], rhs_state);
                return fallthrough_summary(
                    merge_normal_flow_states(analysis, state, rhs_state));
            }

            FlowSummary analyze_comparison_expression(AnalysisState &analysis,
                                                      AstChildren children,
                                                      FlowState state)
            {
                analyze_child_as_expression(analysis, children[0], state);
                // The first comparison always evaluates its RHS. Later
                // comparisons run only if all preceding comparisons succeed.
                analyze_child_as_expression(analysis, children[1], state);
                FlowState exits = state;
                for(size_t idx = 2; idx < children.size(); ++idx)
                {
                    analyze_child_as_expression(analysis, children[idx], state);
                    exits = merge_normal_flow_states(analysis, exits, state);
                }
                return fallthrough_summary(exits);
            }

            FlowSummary analyze_if_statement(AnalysisState &analysis,
                                             AstChildren children,
                                             FlowState state)
            {
                FlowSummary result;
                std::optional<FlowState> next_condition = state;
                for(size_t idx = 0; idx + 1 < children.size(); idx += 2)
                {
                    bool condition_reachable = next_condition.has_value();
                    FlowState condition_state =
                        condition_reachable ? *next_condition
                                            : conservative_flow_state(analysis);
                    FlowSummary condition = analyze_flow_node(
                        analysis, children[idx], condition_state);
                    if(condition_reachable)
                    {
                        append_abrupt_exits(result, condition);
                    }

                    bool branch_reachable = condition_reachable &&
                                            condition.fallthrough.has_value();
                    FlowState branch_state =
                        branch_reachable ? *condition.fallthrough
                                         : conservative_flow_state(analysis);
                    FlowSummary branch = analyze_flow_node(
                        analysis, children[idx + 1], branch_state);
                    if(branch_reachable)
                    {
                        append_abrupt_exits(result, branch);
                        if(branch.fallthrough.has_value())
                        {
                            merge_normal_fallthrough(analysis,
                                                     result.fallthrough,
                                                     *branch.fallthrough);
                        }
                    }

                    next_condition = condition_reachable
                                         ? condition.fallthrough
                                         : std::optional<FlowState>();
                }

                if(children.size() & 1)
                {
                    bool else_reachable = next_condition.has_value();
                    FlowState else_state =
                        else_reachable ? *next_condition
                                       : conservative_flow_state(analysis);
                    FlowSummary else_summary = analyze_flow_node(
                        analysis, children.back(), else_state);
                    if(else_reachable)
                    {
                        append_abrupt_exits(result, else_summary);
                        if(else_summary.fallthrough.has_value())
                        {
                            merge_normal_fallthrough(analysis,
                                                     result.fallthrough,
                                                     *else_summary.fallthrough);
                        }
                    }
                }
                else if(next_condition.has_value())
                {
                    merge_normal_fallthrough(analysis, result.fallthrough,
                                             *next_condition);
                }
                return result;
            }

            FlowSummary analyze_while_statement(AnalysisState &analysis,
                                                AstChildren children,
                                                FlowState state)
            {
                LocalTouches body_touches =
                    collect_local_touches(analysis, children[1]);
                LocalTouches loop_touches = body_touches;
                merge_local_touches(
                    loop_touches, collect_local_touches(analysis, children[0]));
                request_gc_loop_entry_clears(analysis, state, loop_touches);
                FlowState condition_state = state;
                degrade_deleted_to_maybe(condition_state, body_touches);

                FlowSummary condition =
                    analyze_flow_node(analysis, children[0], condition_state);
                FlowSummary result;
                append_abrupt_exits(result, condition);

                FlowState body_state = condition.fallthrough.has_value()
                                           ? *condition.fallthrough
                                           : conservative_flow_state(analysis);
                degrade_deleted_to_maybe(body_state, body_touches);
                FlowSummary body =
                    analyze_flow_node(analysis, children[1], body_state);

                FlowState normal_exit = condition.fallthrough.has_value()
                                            ? *condition.fallthrough
                                            : condition_state;
                apply_loop_exit_conservatism(normal_exit, body_touches);
                if(children.size() == 3)
                {
                    FlowSummary else_summary =
                        analyze_flow_node(analysis, children[2], normal_exit);
                    append_abrupt_exits(result, else_summary);
                    result.fallthrough = else_summary.fallthrough;
                }
                else
                {
                    result.fallthrough = normal_exit;
                }

                for(FlowState break_state: body.breaks)
                {
                    degrade_deleted_to_maybe(break_state, body_touches);
                    merge_normal_fallthrough(analysis, result.fallthrough,
                                             break_state);
                }
                return result;
            }

            FlowSummary analyze_for_statement(AnalysisState &analysis,
                                              AstChildren children,
                                              FlowState state)
            {
                int32_t target_idx = children[0];
                int32_t iterable_idx = children[1];
                int32_t body_idx = children[2];
                FlowSummary result;

                FlowSummary iterable =
                    analyze_flow_node(analysis, iterable_idx, state);
                append_abrupt_exits(result, iterable);
                FlowState iterated_state =
                    iterable.fallthrough.has_value()
                        ? *iterable.fallthrough
                        : conservative_flow_state(analysis);

                LocalTouches body_touches =
                    collect_local_touches(analysis, body_idx);
                int32_t target_binding_idx = -1;
                if(av.kinds[target_idx].node_kind ==
                   AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                {
                    target_binding_idx =
                        find_binding_idx(analysis, av.constants[target_idx]);
                    if(target_binding_idx >= 0)
                    {
                        body_touches.assigned[size_t(target_binding_idx)] =
                            true;
                    }
                }

                LocalTouches loop_touches = body_touches;
                merge_local_touches(
                    loop_touches, collect_local_touches(analysis, target_idx));
                request_gc_loop_entry_clears(analysis, iterated_state,
                                             loop_touches);

                FlowState body_state = iterated_state;
                annotate_for_target_store(analysis, target_idx, body_state);
                degrade_deleted_to_maybe(body_state, body_touches,
                                         target_binding_idx);
                FlowSummary body =
                    analyze_flow_node(analysis, body_idx, body_state);

                FlowState normal_exit = iterated_state;
                apply_loop_exit_conservatism(normal_exit, body_touches);
                if(children.size() == 4)
                {
                    FlowSummary else_summary =
                        analyze_flow_node(analysis, children[3], normal_exit);
                    append_abrupt_exits(result, else_summary);
                    result.fallthrough = else_summary.fallthrough;
                }
                else
                {
                    result.fallthrough = normal_exit;
                }

                for(FlowState break_state: body.breaks)
                {
                    degrade_deleted_to_maybe(break_state, body_touches);
                    merge_normal_fallthrough(analysis, result.fallthrough,
                                             break_state);
                }
                return result;
            }

            FlowSummary analyze_try_except_statement(AnalysisState &analysis,
                                                     AstChildren children,
                                                     size_t end_child_offset,
                                                     FlowState state)
            {
                int32_t body_idx = children[0];
                int32_t else_body_idx = -1;
                size_t handler_end_child_offset = end_child_offset;
                if(try_has_else(children, end_child_offset))
                {
                    else_body_idx =
                        try_else_body_idx(children, end_child_offset);
                    --handler_end_child_offset;
                }

                LocalTouches all_touches = empty_local_touches(analysis);
                LocalTouches protected_touches =
                    collect_local_touches(analysis, body_idx);
                merge_local_touches(all_touches, protected_touches);

                FlowSummary result =
                    analyze_flow_node(analysis, body_idx, state);
                if(else_body_idx >= 0)
                {
                    LocalTouches else_touches =
                        collect_local_touches(analysis, else_body_idx);
                    merge_local_touches(all_touches, else_touches);
                    if(result.fallthrough.has_value())
                    {
                        FlowSummary else_summary = analyze_flow_node(
                            analysis, else_body_idx, *result.fallthrough);
                        result.fallthrough = else_summary.fallthrough;
                        append_abrupt_exits(result, else_summary);
                    }
                    else
                    {
                        FlowState unreachable =
                            conservative_flow_state(analysis);
                        (void)analyze_flow_node(analysis, else_body_idx,
                                                unreachable);
                    }
                }

                FlowState handler_entry = state;
                degrade_touched_to_maybe(handler_entry, protected_touches);
                for(size_t child_offset = 1;
                    child_offset < handler_end_child_offset; ++child_offset)
                {
                    int32_t handler_idx = children[child_offset];
                    AstChildren handler_children = av.children[handler_idx];
                    LocalTouches handler_touches =
                        collect_local_touches(analysis, handler_idx);
                    merge_local_touches(all_touches, handler_touches);

                    FlowState handler_state = handler_entry;
                    if(handler_has_type(handler_children))
                    {
                        analyze_child_as_expression(
                            analysis, handler_type_idx(handler_children),
                            handler_state);
                    }
                    if(handler_has_name(handler_children))
                    {
                        annotate_for_target_store(
                            analysis, handler_name_idx(handler_children),
                            handler_state);
                    }
                    FlowSummary handler = analyze_flow_node(
                        analysis, handler_body_idx(handler_children),
                        handler_state);
                    append_abrupt_exits(result, handler);
                    if(handler.fallthrough.has_value())
                    {
                        merge_fallthrough(result.fallthrough,
                                          *handler.fallthrough);
                    }
                }

                degrade_summary_touched_to_maybe(result, all_touches);
                return result;
            }

            FlowSummary analyze_try_statement(AnalysisState &analysis,
                                              AstChildren children,
                                              FlowState state)
            {
                if(!try_has_finally(children))
                {
                    return analyze_try_except_statement(analysis, children,
                                                        children.size(), state);
                }

                int32_t finally_body_idx = try_finally_body_idx(children);
                LocalTouches all_touches = empty_local_touches(analysis);
                LocalTouches protected_touches = empty_local_touches(analysis);
                for(size_t child_offset = 0; child_offset + 1 < children.size();
                    ++child_offset)
                {
                    merge_local_touches(protected_touches,
                                        collect_local_touches(
                                            analysis, children[child_offset]));
                }
                merge_local_touches(all_touches, protected_touches);

                FlowSummary protected_summary;
                if(children.size() == 2)
                {
                    protected_summary =
                        analyze_flow_node(analysis, children[0], state);
                }
                else
                {
                    protected_summary = analyze_try_except_statement(
                        analysis, children, children.size() - 1, state);
                }

                LocalTouches finally_touches =
                    collect_local_touches(analysis, finally_body_idx);
                merge_local_touches(all_touches, finally_touches);

                FlowState finally_entry = state;
                degrade_touched_to_maybe(finally_entry, protected_touches);
                FlowSummary finally_summary = analyze_flow_node(
                    analysis, finally_body_idx, finally_entry);

                FlowSummary result;
                if(finally_summary.fallthrough.has_value())
                {
                    result = protected_summary;
                    append_abrupt_exits(result, finally_summary);
                }
                else
                {
                    result.breaks = finally_summary.breaks;
                    result.continues = finally_summary.continues;
                }
                degrade_summary_touched_to_maybe(result, all_touches);
                return result;
            }

            FlowSummary analyze_with_statement(AnalysisState &analysis,
                                               AstChildren children,
                                               FlowState state)
            {
                LocalTouches touches = empty_local_touches(analysis);
                for(int32_t child_idx: children)
                {
                    merge_local_touches(
                        touches, collect_local_touches(analysis, child_idx));
                }
                FlowSummary result =
                    analyze_sequence(analysis, children, state);
                FlowState suppressed_exception_exit = state;
                degrade_touched_to_maybe(suppressed_exception_exit, touches);
                merge_fallthrough(result.fallthrough,
                                  suppressed_exception_exit);
                degrade_summary_touched_to_maybe(result, touches);
                return result;
            }

            FlowSummary analyze_flow_node(AnalysisState &analysis,
                                          int32_t node_idx, FlowState state)
            {
                AstKind kind = av.kinds[node_idx];
                AstChildren children = av.children[node_idx];

                auto annotate_read = [&](int32_t read_idx) {
                    compilation.loads[read_idx] = make_access(
                        analysis, av.constants[read_idx], state, true);
                };
                auto annotate_write = [&](int32_t write_idx) {
                    compilation.stores[write_idx] = make_access(
                        analysis, av.constants[write_idx], state, false);
                    mark_local_presence(analysis, state,
                                        av.constants[write_idx],
                                        Presence::Present);
                };
                auto annotate_delete = [&](int32_t delete_idx) {
                    compilation.deletes[delete_idx] = make_access(
                        analysis, av.constants[delete_idx], state, true);
                    mark_local_presence(analysis, state,
                                        av.constants[delete_idx],
                                        Presence::Missing);
                };
                auto annotate_named_definition = [&](int32_t definition_idx) {
                    compilation.stores[definition_idx] = make_access(
                        analysis, av.constants[definition_idx], state, false);
                    mark_local_presence(analysis, state,
                                        av.constants[definition_idx],
                                        Presence::Present);
                };

                switch(kind.node_kind)
                {
                    case AstNodeKind::EXPRESSION_CALL:
                        {
                            analyze_child_as_expression(analysis, children[0],
                                                        state);
                            AstChildren arguments = av.children[children[1]];
                            // CPython evaluates positional/starred expressions
                            // before keywords, regardless of textual
                            // interleaving.
                            for(bool keywords: {false, true})
                            {
                                for(int32_t argument: arguments)
                                {
                                    bool keyword =
                                        av.kinds[argument].node_kind ==
                                        AstNodeKind::CALL_ARGUMENT_KEYWORD;
                                    if(keyword == keywords)
                                    {
                                        analyze_child_as_expression(
                                            analysis, argument, state);
                                    }
                                }
                            }
                            return fallthrough_summary(state);
                        }

                    case AstNodeKind::EXPRESSION_VARIABLE_REFERENCE:
                        annotate_read(node_idx);
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_ASSIGN:
                    case AstNodeKind::EXPRESSION_ASSIGN:
                        {
                            int32_t lhs_idx = children[0];
                            AstNodeKind lhs_kind = av.kinds[lhs_idx].node_kind;
                            if(lhs_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                if(kind.operator_kind != AstOperatorKind::NOP)
                                {
                                    annotate_read(lhs_idx);
                                }
                                analyze_child_as_expression(analysis,
                                                            children[1], state);
                                annotate_write(lhs_idx);
                                return fallthrough_summary(state);
                            }

                            if(kind.operator_kind == AstOperatorKind::NOP)
                            {
                                analyze_child_as_expression(analysis,
                                                            children[1], state);
                                analyze_child_as_expression(analysis, lhs_idx,
                                                            state);
                            }
                            else
                            {
                                analyze_child_as_expression(analysis, lhs_idx,
                                                            state);
                                analyze_child_as_expression(analysis,
                                                            children[1], state);
                            }
                            return fallthrough_summary(state);
                        }

                    case AstNodeKind::STATEMENT_IMPORT:
                        for(int32_t alias_idx: children)
                        {
                            annotate_write(av.children[alias_idx][0]);
                        }
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_IMPORT_FROM:
                        for(size_t child_offset = 1;
                            child_offset < children.size(); ++child_offset)
                        {
                            int32_t alias_idx = children[child_offset];
                            if(av.kinds[alias_idx].node_kind ==
                               AstNodeKind::IMPORT_STAR)
                            {
                                continue;
                            }
                            annotate_write(av.children[alias_idx][0]);
                        }
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE:
                    case AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE:
                        if(children.size() == 3)
                        {
                            if(av.kinds[children[0]].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                analyze_child_as_expression(analysis,
                                                            children[2], state);
                                annotate_write(children[0]);
                                return fallthrough_summary(state);
                            }
                            analyze_child_as_expression(analysis, children[2],
                                                        state);
                            analyze_child_as_expression(analysis, children[0],
                                                        state);
                        }
                        else if(av.kinds[children[0]].node_kind !=
                                AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                        {
                            analyze_child_as_expression(analysis, children[0],
                                                        state);
                        }
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_DEL:
                        for(int32_t target_idx: children)
                        {
                            if(av.kinds[target_idx].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                annotate_delete(target_idx);
                            }
                            else
                            {
                                analyze_child_as_expression(analysis,
                                                            target_idx, state);
                            }
                        }
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_SEQUENCE:
                    case AstNodeKind::STATEMENT_EXPRESSION:
                        return analyze_sequence(analysis, children, state);

                    case AstNodeKind::EXPRESSION_SHORTCUTTING_BINARY:
                        return analyze_shortcutting_expression(analysis,
                                                               children, state);

                    case AstNodeKind::EXPRESSION_COMPARISON:
                        return analyze_comparison_expression(analysis, children,
                                                             state);

                    case AstNodeKind::EXPRESSION_IF:
                        {
                            analyze_child_as_expression(analysis, children[0],
                                                        state);
                            FlowState body_state = state;
                            FlowState alternative_state = state;
                            analyze_child_as_expression(analysis, children[1],
                                                        body_state);
                            analyze_child_as_expression(analysis, children[2],
                                                        alternative_state);
                            return fallthrough_summary(merge_normal_flow_states(
                                analysis, body_state, alternative_state));
                        }

                    case AstNodeKind::STATEMENT_IF:
                        return analyze_if_statement(analysis, children, state);

                    case AstNodeKind::STATEMENT_WHILE:
                        return analyze_while_statement(analysis, children,
                                                       state);

                    case AstNodeKind::STATEMENT_FOR:
                        return analyze_for_statement(analysis, children, state);

                    case AstNodeKind::STATEMENT_WITH:
                        return analyze_with_statement(analysis, children,
                                                      state);

                    case AstNodeKind::WITH_ITEM:
                        analyze_child_as_expression(analysis, children[0],
                                                    state);
                        if(children.size() == 2)
                        {
                            int32_t target_idx = children[1];
                            if(av.kinds[target_idx].node_kind ==
                               AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
                            {
                                annotate_write(target_idx);
                            }
                            else
                            {
                                analyze_child_as_expression(analysis,
                                                            target_idx, state);
                            }
                        }
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_TRY:
                        return analyze_try_statement(analysis, children, state);

                    case AstNodeKind::STATEMENT_FUNCTION_DEF:
                        {
                            for(int32_t decorator:
                                av.definition_decorators(node_idx))
                            {
                                analyze_child_as_expression(analysis, decorator,
                                                            state);
                            }
                            for(int32_t default_idx:
                                function_default_nodes(av, children[0]))
                            {
                                analyze_child_as_expression(analysis,
                                                            default_idx, state);
                            }
                            annotate_named_definition(node_idx);
                            return fallthrough_summary(state);
                        }

                    case AstNodeKind::EXPRESSION_LAMBDA:
                        for(int32_t default_idx:
                            function_default_nodes(av, children[0]))
                        {
                            analyze_child_as_expression(analysis, default_idx,
                                                        state);
                        }
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_CLASS_DEF:
                        for(int32_t decorator:
                            av.definition_decorators(node_idx))
                        {
                            analyze_child_as_expression(analysis, decorator,
                                                        state);
                        }
                        for(int32_t base_idx: av.children[children[0]])
                        {
                            analyze_child_as_expression(analysis, base_idx,
                                                        state);
                        }
                        annotate_named_definition(node_idx);
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_RETURN:
                        if(!children.empty())
                        {
                            analyze_child_as_expression(analysis, children[0],
                                                        state);
                        }
                        return FlowSummary{};

                    case AstNodeKind::STATEMENT_RAISE:
                        if(!children.empty())
                        {
                            analyze_child_as_expression(analysis, children[0],
                                                        state);
                        }
                        return FlowSummary{};

                    case AstNodeKind::STATEMENT_ASSERT:
                        analyze_child_as_expression(analysis, children[0],
                                                    state);
                        if(children.size() == 2)
                        {
                            FlowState message_state = state;
                            (void)analyze_flow_node(analysis, children[1],
                                                    message_state);
                        }
                        return fallthrough_summary(state);

                    case AstNodeKind::STATEMENT_BREAK:
                        {
                            FlowSummary summary;
                            summary.breaks.push_back(state);
                            return summary;
                        }

                    case AstNodeKind::STATEMENT_CONTINUE:
                        {
                            FlowSummary summary;
                            summary.continues.push_back(state);
                            return summary;
                        }

                    case AstNodeKind::STATEMENT_PASS:
                    case AstNodeKind::STATEMENT_GLOBAL:
                    case AstNodeKind::STATEMENT_NONLOCAL:
                        return fallthrough_summary(state);

                    case AstNodeKind::EXPRESSION_SLICE:
                        for(int32_t child_idx: children)
                        {
                            if(child_idx >= 0)
                            {
                                analyze_child_as_expression(analysis, child_idx,
                                                            state);
                            }
                        }
                        return fallthrough_summary(state);

                    default:
                        for(int32_t child_idx: children)
                        {
                            analyze_child_as_expression(analysis, child_idx,
                                                        state);
                        }
                        return fallthrough_summary(state);
                }
            }
        };
    }  // namespace

    Expected<CompilationScopeAnalysis>
    analyze_compilation_scopes(ThreadState *thread, const AstVector &av)
    {
        return ScopeAnalyzer(thread, av).run();
    }

}  // namespace cl
