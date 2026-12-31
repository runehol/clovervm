#ifndef CL_CODEGEN_SCOPE_ANALYSIS_H
#define CL_CODEGEN_SCOPE_ANALYSIS_H

#include "bytecode/code_object.h"
#include "compiler/ast.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace cl
{
    enum class CodegenMode
    {
        Module,
        Class,
        Function
    };

    enum class BindingScope
    {
        Local,
        Cell,
        Free,
        Global
    };

    enum class Presence
    {
        Present,
        Missing,
        Maybe
    };

    struct BindingInfo
    {
        Value name = Value::None();
        BindingScope scope = BindingScope::Global;
        uint32_t local_slot_idx = 0;
        Presence initial_presence = Presence::Missing;
        // Required by checked accesses or GC-visible normal-flow joins.
        bool needs_entry_clear = false;
        bool expression_assigned = false;
        RegisterIndex reg = 0;
    };

    struct NameAccessAnalysis
    {
        BindingScope scope = BindingScope::Global;
        Presence presence = Presence::Maybe;
        RegisterIndex reg = 0;
        // Copy the operand if a later expression could overwrite this local.
        bool expression_assigned = false;
    };

    struct ScopeAnalysis
    {
        struct FreeBinding
        {
            uint32_t binding_index;
            uint32_t parent_binding_index;
        };

        CodegenMode mode = CodegenMode::Module;
        std::wstring lexical_qualname;
        uint32_t n_slots = 0;
        std::vector<BindingInfo> bindings;
        std::vector<uint32_t> named_bindings_in_slot_order;
        std::vector<FreeBinding> free_bindings;
        AstChildren child_definitions;
    };

    struct CompilationScopeAnalysis
    {
        std::unordered_map<int32_t, ScopeAnalysis> scopes_by_body;
        std::vector<std::optional<NameAccessAnalysis>> loads;
        std::vector<std::optional<NameAccessAnalysis>> stores;
        std::vector<std::optional<NameAccessAnalysis>> deletes;

        explicit CompilationScopeAnalysis(size_t n_nodes)
            : loads(n_nodes), stores(n_nodes), deletes(n_nodes)
        {
        }
    };

    Expected<CompilationScopeAnalysis>
    analyze_compilation_scopes(ThreadState *thread, const AstVector &av);

}  // namespace cl

#endif  // CL_CODEGEN_SCOPE_ANALYSIS_H
