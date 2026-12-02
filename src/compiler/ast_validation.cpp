#include "compiler/ast_validation.h"
#include "builtin_types/str.h"
#include "compiler/ast.h"
#include <absl/container/flat_hash_set.h>
#include <cstddef>
#include <string>
#include <string_view>

namespace cl
{
    Expected<void> validate_ast(const AstVector &av)
    {
        absl::flat_hash_set<std::wstring_view> parameter_names;
        // Parsed nodes in discarded annotations remain in the AST arena.
        for(size_t node_idx = 0; node_idx < av.size(); ++node_idx)
        {
            if(av.kinds[node_idx].node_kind != AstNodeKind::PARAMETER_SIGNATURE)
            {
                continue;
            }
            parameter_names.clear();
            for(int32_t group_idx: av.children[node_idx])
            {
                for(int32_t parameter_idx: av.children[group_idx])
                {
                    auto name = string_view(TValue<String>::from_value_assumed(
                        av.constants[parameter_idx]));
                    if(name == L"__debug__")
                    {
                        return Expected<void>::raise_exception(
                            L"SyntaxError", L"cannot assign to __debug__");
                    }
                    if(!parameter_names.insert(name).second)
                    {
                        std::wstring message = L"duplicate argument '";
                        message += name;
                        message += L"' in function definition";
                        return Expected<void>::raise_exception(L"SyntaxError",
                                                               message.c_str());
                    }
                }
            }
        }
        return Expected<void>::ok();
    }
}  // namespace cl
