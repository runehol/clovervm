#include "compiler/ast_validation.h"
#include "builtin_types/str.h"
#include "compiler/ast.h"
#include <absl/container/flat_hash_set.h>
#include <cstddef>
#include <string>
#include <string_view>

namespace cl
{
    namespace
    {
        enum class BodyKind
        {
            Module,
            Function,
            Class
        };

        struct StatementContext
        {
            BodyKind body;
            bool in_loop = false;
        };

        [[nodiscard]] Expected<void>
        validate_statement(ThreadState *thread, const AstVector &av,
                           int32_t node_idx, StatementContext context)
        {
            AstNodeKind kind = av.kinds[node_idx].node_kind;
            const AstChildren &children = av.children[node_idx];
            switch(kind)
            {
                case AstNodeKind::STATEMENT_FUNCTION_DEF:
                    return validate_statement(thread, av, children[1],
                                              {BodyKind::Function});
                case AstNodeKind::STATEMENT_CLASS_DEF:
                    return validate_statement(thread, av, children[1],
                                              {BodyKind::Class});

                case AstNodeKind::STATEMENT_FOR:
                case AstNodeKind::STATEMENT_WHILE:
                    {
                        size_t body_offset =
                            kind == AstNodeKind::STATEMENT_FOR ? 2 : 1;
                        auto loop_context = context;
                        loop_context.in_loop = true;
                        CL_TRY(validate_statement(
                            thread, av, children[body_offset], loop_context));
                        if(children.size() > body_offset + 1)
                        {
                            CL_TRY(validate_statement(thread, av,
                                                      children[body_offset + 1],
                                                      context));
                        }
                        break;
                    }

                case AstNodeKind::STATEMENT_SEQUENCE:
                case AstNodeKind::STATEMENT_IF:
                case AstNodeKind::STATEMENT_TRY:
                    for(int32_t child_idx: children)
                    {
                        CL_TRY(
                            validate_statement(thread, av, child_idx, context));
                    }
                    break;

                case AstNodeKind::STATEMENT_WITH:
                case AstNodeKind::STATEMENT_EXCEPT_HANDLER:
                case AstNodeKind::STATEMENT_ELSE_HANDLER:
                case AstNodeKind::STATEMENT_FINALLY_HANDLER:
                    return validate_statement(thread, av, children.back(),
                                              context);

                case AstNodeKind::STATEMENT_BREAK:
                    if(!context.in_loop)
                    {
                        return Expected<void>::raise_exception(
                            thread, L"SyntaxError", L"'break' outside loop");
                    }
                    break;
                case AstNodeKind::STATEMENT_CONTINUE:
                    if(!context.in_loop)
                    {
                        return Expected<void>::raise_exception(
                            thread, L"SyntaxError",
                            L"'continue' not properly in loop");
                    }
                    break;
                case AstNodeKind::STATEMENT_RETURN:
                    if(context.body != BodyKind::Function)
                    {
                        return Expected<void>::raise_exception(
                            thread, L"SyntaxError",
                            L"'return' outside function");
                    }
                    break;
                case AstNodeKind::STATEMENT_IMPORT_FROM:
                    if(context.body != BodyKind::Module &&
                       children.size() == 2 &&
                       av.kinds[children[1]].node_kind ==
                           AstNodeKind::IMPORT_STAR)
                    {
                        return Expected<void>::raise_exception(
                            thread, L"SyntaxError",
                            L"import * only allowed at module level");
                    }
                    break;

                default:
                    break;
            }
            return Expected<void>::ok();
        }
    }  // namespace

    Expected<void> validate_ast(ThreadState *thread, const AstVector &av)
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
                            thread, L"SyntaxError",
                            L"cannot assign to __debug__");
                    }
                    if(!parameter_names.insert(name).second)
                    {
                        std::wstring message = L"duplicate argument '";
                        message += name;
                        message += L"' in function definition";
                        return Expected<void>::raise_exception(
                            thread, L"SyntaxError", message.c_str());
                    }
                }
            }
        }
        return validate_statement(thread, av, av.root_node, {BodyKind::Module});
    }
}  // namespace cl
