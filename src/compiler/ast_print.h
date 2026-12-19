#ifndef CL_AST_PRINT_H
#define CL_AST_PRINT_H

#include "builtin_types/str.h"
#include "builtin_types/unicode.h"
#include "compiler/ast.h"
#include "compiler/tokenizer.h"
#include "object_model/typed_value.h"
#include "runtime/fatal.h"
#include <algorithm>
#include <cassert>
#include <fmt/format.h>
#include <string>

static inline std::string narrow_wstring_view_ast(std::wstring_view s)
{
    return cl::unicode::encode_utf8(s);
}

static inline cl::TValue<cl::String>
ast_print_string_constant(const cl::AstVector &av, int32_t node_idx)
{
    return cl::TValue<cl::String>::from_value_assumed(av.constants[node_idx]);
}

template <> struct fmt::formatter<cl::AstOperatorKind>
{
    constexpr auto parse(format_parse_context &ctx) { return ctx.end(); }

    template <typename FormatContext>
    auto format(const cl::AstOperatorKind ok, FormatContext &ctx) const
        -> decltype(ctx.out())
    {
        auto &&out = ctx.out();
        switch(ok)
        {
            case cl::AstOperatorKind::NOP:
                return fmt::format_to(out, "");
            case cl::AstOperatorKind::DOT:
                return fmt::format_to(out, ".");
            case cl::AstOperatorKind::SUBSCRIPT:
                return fmt::format_to(out, "[");

            case cl::AstOperatorKind::ADD:
                return fmt::format_to(out, "+");
            case cl::AstOperatorKind::SUBTRACT:
                return fmt::format_to(out, "-");
            case cl::AstOperatorKind::MULTIPLY:
                return fmt::format_to(out, "*");
            case cl::AstOperatorKind::DIVIDE:
                return fmt::format_to(out, "/");
            case cl::AstOperatorKind::INT_DIVIDE:
                return fmt::format_to(out, "//");
            case cl::AstOperatorKind::MATMULT:
                return fmt::format_to(out, "@");
            case cl::AstOperatorKind::POWER:
                return fmt::format_to(out, "**");
            case cl::AstOperatorKind::LEFTSHIFT:
                return fmt::format_to(out, "<<");
            case cl::AstOperatorKind::RIGHTSHIFT:
                return fmt::format_to(out, ">>");
            case cl::AstOperatorKind::MODULO:
                return fmt::format_to(out, "%");
            case cl::AstOperatorKind::BITWISE_OR:
                return fmt::format_to(out, "|");
            case cl::AstOperatorKind::BITWISE_AND:
                return fmt::format_to(out, "&");
            case cl::AstOperatorKind::BITWISE_XOR:
                return fmt::format_to(out, "^");

            case cl::AstOperatorKind::EQUAL:
                return fmt::format_to(out, "==");
            case cl::AstOperatorKind::NOT_EQUAL:
                return fmt::format_to(out, "!=");
            case cl::AstOperatorKind::LESS:
                return fmt::format_to(out, "<");
            case cl::AstOperatorKind::LESS_EQUAL:
                return fmt::format_to(out, "<=");
            case cl::AstOperatorKind::GREATER:
                return fmt::format_to(out, ">");
            case cl::AstOperatorKind::GREATER_EQUAL:
                return fmt::format_to(out, ">=");
            case cl::AstOperatorKind::IS:
                return fmt::format_to(out, "is");
            case cl::AstOperatorKind::IS_NOT:
                return fmt::format_to(out, "is not");
            case cl::AstOperatorKind::IN:
                return fmt::format_to(out, "in");
            case cl::AstOperatorKind::NOT_IN:
                return fmt::format_to(out, "not in");

            case cl::AstOperatorKind::SHORTCUTTING_AND:
                return fmt::format_to(out, "and");

            case cl::AstOperatorKind::SHORTCUTTING_OR:
                return fmt::format_to(out, "or");

            case cl::AstOperatorKind::NOT:
                return fmt::format_to(out, "not");
            case cl::AstOperatorKind::NEGATE:
                return fmt::format_to(out, "-");
            case cl::AstOperatorKind::PLUS:
                return fmt::format_to(out, "+");
            case cl::AstOperatorKind::BITWISE_NOT:
                return fmt::format_to(out, "^");

            case cl::AstOperatorKind::NONE:
                return fmt::format_to(out, "None");
            case cl::AstOperatorKind::TRUE:
                return fmt::format_to(out, "True");
            case cl::AstOperatorKind::FALSE:
                return fmt::format_to(out, "False");
            case cl::AstOperatorKind::ELLIPSIS:
                return fmt::format_to(out, "...");

            case cl::AstOperatorKind::NUMBER:
            case cl::AstOperatorKind::STRING:
            case cl::AstOperatorKind::BYTES:
                return out;
        }
        return fmt::format_to(out, "<unknown>");
    }
};

template <> struct fmt::formatter<cl::AstVector>
{
    constexpr auto parse(format_parse_context &ctx) { return ctx.end(); }

    template <typename Out> void emit_indent(Out &out, uint32_t indent) const
    {
        for(uint32_t i = 0; i < indent; ++i)
        {
            fmt::format_to(out, "    ");
        }
    }

    template <typename Out>
    void render_parameters(const cl::AstVector &av, Out &out,
                           int32_t signature_idx, uint32_t indent) const
    {
        const cl::AstChildren &children = av.children[signature_idx];
        bool needs_separator = false;
        auto render_parameter_list = [&](int32_t sequence_idx) {
            cl::AstChildren sequence_children = av.children[sequence_idx];
            for(size_t i = 0; i < sequence_children.size(); ++i)
            {
                if(needs_separator)
                {
                    fmt::format_to(out, ", ");
                }
                render_node(av, out, sequence_children[i], indent,
                            cl::ExpressionPrecedence::Lowest);
                needs_separator = true;
            }
        };

        render_parameter_list(children[0]);
        if(!av.children[children[0]].empty())
        {
            if(needs_separator)
            {
                fmt::format_to(out, ", ");
            }
            fmt::format_to(out, "/");
            needs_separator = true;
        }
        render_parameter_list(children[1]);
        cl::AstChildren vararg_children = av.children[children[2]];
        cl::AstChildren kwonly_children = av.children[children[3]];
        if(!vararg_children.empty())
        {
            if(needs_separator)
            {
                fmt::format_to(out, ", ");
            }
            render_node(av, out, vararg_children[0], indent,
                        cl::ExpressionPrecedence::Lowest);
            needs_separator = true;
        }
        else if(!kwonly_children.empty())
        {
            if(needs_separator)
            {
                fmt::format_to(out, ", ");
            }
            fmt::format_to(out, "*");
            needs_separator = true;
        }
        render_parameter_list(children[3]);
        cl::AstChildren kwarg_children = av.children[children[4]];
        if(!kwarg_children.empty())
        {
            if(needs_separator)
            {
                fmt::format_to(out, ", ");
            }
            render_node(av, out, kwarg_children[0], indent,
                        cl::ExpressionPrecedence::Lowest);
        }
    }

    template <typename Out>
    void render_node(const cl::AstVector &av, Out &out, int32_t node_idx,
                     uint32_t indent,
                     cl::ExpressionPrecedence outer_precedence) const
    {
        assert(node_idx >= 0);
        cl::AstKind kind = av.kinds[node_idx];
        cl::ExpressionPrecedence self_precedence = precedence_for_kind(kind);
        // A slice is subscript syntax, not an expression that can be grouped.
        bool needs_parentheses =
            is_expression(kind.node_kind) &&
            kind.node_kind != cl::AstNodeKind::EXPRESSION_SLICE &&
            self_precedence <= outer_precedence;
        if(needs_parentheses)
        {
            fmt::format_to(out, "(");
        }

        const cl::AstChildren &children = av.children[node_idx];
        switch(kind.node_kind)
        {
            case cl::AstNodeKind::STATEMENT_ASSIGN:
                emit_indent(out, indent);
                render_node(av, out, children[0], indent, self_precedence);
                fmt::format_to(out, " {}= ", kind.operator_kind);
                render_node(av, out, children[1], indent, self_precedence);
                fmt::format_to(out, "\n");
                break;
            case cl::AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE:
            case cl::AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE:
                {
                    emit_indent(out, indent);
                    bool parenthesized_name =
                        kind.node_kind ==
                            cl::AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE &&
                        av.kinds[children[0]].node_kind ==
                            cl::AstNodeKind::EXPRESSION_VARIABLE_REFERENCE;
                    if(parenthesized_name)
                    {
                        fmt::format_to(out, "(");
                    }
                    render_node(av, out, children[0], indent, self_precedence);
                    if(parenthesized_name)
                    {
                        fmt::format_to(out, ")");
                    }
                    fmt::format_to(out, ": ");
                    render_node(av, out, children[1], indent, self_precedence);
                    if(children.size() == 3)
                    {
                        fmt::format_to(out, " = ");
                        render_node(av, out, children[2], indent,
                                    self_precedence);
                    }
                    fmt::format_to(out, "\n");
                    break;
                }
            case cl::AstNodeKind::EXPRESSION_ASSIGN:
                render_node(av, out, children[0], indent, self_precedence);
                assert(kind.operator_kind == cl::AstOperatorKind::NOP);
                fmt::format_to(out, " := ");
                render_node(av, out, children[1], indent, self_precedence);
                break;

            case cl::AstNodeKind::EXPRESSION_BINARY:
            case cl::AstNodeKind::EXPRESSION_SHORTCUTTING_BINARY:
                if(kind.operator_kind == cl::AstOperatorKind::SUBSCRIPT)
                {
                    render_node(av, out, children[0], indent, self_precedence);
                    fmt::format_to(out, "[");
                    render_node(av, out, children[1], indent,
                                cl::ExpressionPrecedence::Lowest);
                    fmt::format_to(out, "]");
                    break;
                }
                render_node(av, out, children[0], indent, self_precedence);
                fmt::format_to(out, " {} ", kind.operator_kind);
                render_node(av, out, children[1], indent, self_precedence);
                break;
            case cl::AstNodeKind::EXPRESSION_LAMBDA:
                fmt::format_to(out, "lambda");
                if(std::ranges::any_of(
                       av.children[children[0]], [&](int32_t group_idx) {
                           return !av.children[group_idx].empty();
                       }))
                {
                    fmt::format_to(out, " ");
                    render_parameters(av, out, children[0], indent);
                }
                fmt::format_to(out, ": ");
                render_node(av, out, children[1], indent,
                            cl::ExpressionPrecedence::Lowest);
                break;
            case cl::AstNodeKind::EXPRESSION_IF:
                render_node(av, out, children[1], indent, self_precedence);
                fmt::format_to(out, " if ");
                render_node(av, out, children[0], indent, self_precedence);
                fmt::format_to(out, " else ");
                render_node(av, out, children[2], indent,
                            cl::ExpressionPrecedence::Lowest);
                break;
            case cl::AstNodeKind::EXPRESSION_UNARY:
                fmt::format_to(out, "{} ", kind.operator_kind);
                render_node(av, out, children[0], indent, self_precedence);
                break;
            case cl::AstNodeKind::EXPRESSION_LITERAL:
                if(kind.operator_kind == cl::AstOperatorKind::NUMBER)
                {
                    fmt::format_to(
                        out, "{}",
                        narrow_wstring_view_ast(string_for_number_token(
                            *av.compilation_unit,
                            av.source_offsets[node_idx])));
                }
                else if(kind.operator_kind == cl::AstOperatorKind::STRING)
                {
                    fmt::format_to(
                        out, " {}",
                        narrow_wstring_view_ast(string_for_string_token(
                            *av.compilation_unit,
                            av.source_offsets[node_idx])));
                }
                else if(kind.operator_kind == cl::AstOperatorKind::ELLIPSIS)
                {
                    fmt::format_to(out, "...");
                }
                break;
            case cl::AstNodeKind::EXPRESSION_VARIABLE_REFERENCE:
                fmt::format_to(out, "{}",
                               narrow_wstring_view_ast(string_as_wchar_t(
                                   ast_print_string_constant(av, node_idx))));
                break;

            case cl::AstNodeKind::EXPRESSION_ATTRIBUTE:
                render_node(av, out, children[0], indent, self_precedence);
                fmt::format_to(out, ".{}",
                               narrow_wstring_view_ast(string_as_wchar_t(
                                   ast_print_string_constant(av, node_idx))));
                break;

            case cl::AstNodeKind::EXPRESSION_SLICE:
                if(children[0] >= 0)
                {
                    render_node(av, out, children[0], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, ":");
                if(children[1] >= 0)
                {
                    render_node(av, out, children[1], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                if(children[2] >= 0)
                {
                    fmt::format_to(out, ":");
                    render_node(av, out, children[2], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;

            case cl::AstNodeKind::EXPRESSION_COMPARISON_FRAGMENT:
                cl::fatal("AST comparison fragment should be handled by "
                          "EXPRESSION_COMPARISON");

            case cl::AstNodeKind::EXPRESSION_COMPARISON:
                render_node(av, out, children[0], indent, self_precedence);
                for(size_t i = 1; i < children.size(); ++i)
                {
                    uint32_t ch = children[i];
                    cl::AstKind ch_kind = av.kinds[ch];
                    uint32_t ch_child = av.children[ch][0];
                    fmt::format_to(out, " {} ", ch_kind.operator_kind);
                    render_node(av, out, ch_child, indent, self_precedence);
                }
                break;

            case cl::AstNodeKind::EXPRESSION_LIST:
                fmt::format_to(out, "[");
                for(size_t i = 0; i < children.size(); ++i)
                {
                    if(i != 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[i], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "]");
                break;

            case cl::AstNodeKind::EXPRESSION_DICT:
                fmt::format_to(out, "{{");
                for(size_t i = 0; i < children.size(); i += 2)
                {
                    if(i != 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[i], indent,
                                cl::ExpressionPrecedence::Lowest);
                    fmt::format_to(out, ": ");
                    render_node(av, out, children[i + 1], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "}}");
                break;

            case cl::AstNodeKind::EXPRESSION_TUPLE:
                fmt::format_to(out, "(");
                for(size_t i = 0; i < children.size(); ++i)
                {
                    if(i != 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[i], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                if(children.size() == 1)
                {
                    fmt::format_to(out, ",");
                }
                fmt::format_to(out, ")");
                break;

            case cl::AstNodeKind::EXPRESSION_CALL:
                render_node(av, out, children[0], indent, self_precedence);
                render_node(av, out, children[1], indent, self_precedence);
                break;

            case cl::AstNodeKind::CALL_ARGUMENT_POSITIONAL:
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                break;

            case cl::AstNodeKind::CALL_ARGUMENT_STARRED:
                fmt::format_to(out, "*");
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::BitwiseOr);
                break;

            case cl::AstNodeKind::CALL_ARGUMENT_KEYWORD:
                if(av.constants[node_idx].value().is_none())
                {
                    fmt::format_to(out, "**");
                }
                else
                {
                    fmt::format_to(
                        out, "{}=",
                        narrow_wstring_view_ast(string_as_wchar_t(
                            ast_print_string_constant(av, node_idx))));
                }
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                break;

            case cl::AstNodeKind::PARAMETER_SIGNATURE:
                fmt::format_to(out, "(");
                render_parameters(av, out, node_idx, indent);
                fmt::format_to(out, ")");
                break;

            case cl::AstNodeKind::PARAMETER_SEQUENCE:
                fmt::format_to(out, "(");
                for(size_t i = 0; i < children.size(); ++i)
                {
                    if(i != 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[i], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, ")");
                break;

            case cl::AstNodeKind::PARAMETER:
                fmt::format_to(out, "{}",
                               narrow_wstring_view_ast(string_as_wchar_t(
                                   ast_print_string_constant(av, node_idx))));
                if(!children.empty())
                {
                    fmt::format_to(out, "=");
                    render_node(av, out, children[0], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;

            case cl::AstNodeKind::PARAMETER_VARARGS:
                fmt::format_to(out, "*{}",
                               narrow_wstring_view_ast(string_as_wchar_t(
                                   ast_print_string_constant(av, node_idx))));
                break;

            case cl::AstNodeKind::PARAMETER_KWARGS:
                fmt::format_to(out, "**{}",
                               narrow_wstring_view_ast(string_as_wchar_t(
                                   ast_print_string_constant(av, node_idx))));
                break;

            case cl::AstNodeKind::DECORATOR_SEQUENCE:
                for(int32_t decorator: children)
                {
                    emit_indent(out, indent);
                    fmt::format_to(out, "@");
                    render_node(av, out, decorator, indent,
                                cl::ExpressionPrecedence::Lowest);
                    fmt::format_to(out, "\n");
                }
                break;

            case cl::AstNodeKind::STATEMENT_FUNCTION_DEF:
                if(children.size() == 3)
                {
                    render_node(av, out, children[2], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                emit_indent(out, indent);
                fmt::format_to(out, "def {}",
                               narrow_wstring_view_ast(string_as_wchar_t(
                                   ast_print_string_constant(av, node_idx))));

                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                fmt::format_to(out, ":\n");
                render_node(av, out, children[1], indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                break;
            case cl::AstNodeKind::STATEMENT_CLASS_DEF:
                if(children.size() == 3)
                {
                    render_node(av, out, children[2], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                emit_indent(out, indent);
                fmt::format_to(out, "class {}",
                               narrow_wstring_view_ast(string_as_wchar_t(
                                   ast_print_string_constant(av, node_idx))));
                if(!av.children[children[0]].empty())
                {
                    render_node(av, out, children[0], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, ":\n");
                render_node(av, out, children[1], indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                break;

            case cl::AstNodeKind::STATEMENT_EXPRESSION:
                emit_indent(out, indent);
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                fmt::format_to(out, "\n");
                break;
            case cl::AstNodeKind::STATEMENT_IF:
                emit_indent(out, indent);
                fmt::format_to(out, "if ");
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                fmt::format_to(out, ":\n");
                render_node(av, out, children[1], indent + 1,
                            cl::ExpressionPrecedence::Lowest);

                for(size_t child_offset = 2; child_offset < children.size() - 1;
                    child_offset += 2)
                {
                    fmt::format_to(out, "elif ");
                    render_node(av, out, children[child_offset + 0], indent,
                                cl::ExpressionPrecedence::Lowest);
                    fmt::format_to(out, ":\n");
                    render_node(av, out, children[child_offset + 1], indent + 1,
                                cl::ExpressionPrecedence::Lowest);
                }
                if(children.size() & 1)  // if odd, we have an else block
                {
                    emit_indent(out, indent);
                    fmt::format_to(out, "else:\n");
                    render_node(av, out, children.back(), indent + 1,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;

            case cl::AstNodeKind::STATEMENT_WHILE:
                emit_indent(out, indent);
                fmt::format_to(out, "while ");
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                fmt::format_to(out, ":\n");
                render_node(av, out, children[1], indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                if(children.size() == 3)
                {
                    emit_indent(out, indent);
                    fmt::format_to(out, "else:\n");
                    render_node(av, out, children[2], indent + 1,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;

            case cl::AstNodeKind::STATEMENT_FOR:
                emit_indent(out, indent);
                fmt::format_to(out, "for ");
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                fmt::format_to(out, " in ");
                render_node(av, out, children[1], indent,
                            cl::ExpressionPrecedence::Lowest);
                fmt::format_to(out, ":\n");
                render_node(av, out, children[2], indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                if(children.size() == 4)
                {
                    emit_indent(out, indent);
                    fmt::format_to(out, "else:\n");
                    render_node(av, out, children[3], indent + 1,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;

            case cl::AstNodeKind::STATEMENT_WITH:
                emit_indent(out, indent);
                fmt::format_to(out, "with ");
                for(size_t idx = 0; idx + 1 < children.size(); ++idx)
                {
                    if(idx != 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[idx], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, ":\n");
                render_node(av, out, children.back(), indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                break;

            case cl::AstNodeKind::WITH_ITEM:
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                if(children.size() == 2)
                {
                    fmt::format_to(out, " as ");
                    render_node(av, out, children[1], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;

            case cl::AstNodeKind::STATEMENT_TRY:
                emit_indent(out, indent);
                fmt::format_to(out, "try:\n");
                render_node(av, out, children[0], indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                for(size_t child_offset = 1; child_offset < children.size();
                    ++child_offset)
                {
                    render_node(av, out, children[child_offset], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;

            case cl::AstNodeKind::STATEMENT_EXCEPT_HANDLER:
                {
                    const auto handler = av.except_handler(node_idx);
                    emit_indent(out, indent);
                    fmt::format_to(out, "except");
                    if(handler.type >= 0)
                    {
                        fmt::format_to(out, " ");
                        render_node(av, out, handler.type, indent,
                                    cl::ExpressionPrecedence::Lowest);
                        if(handler.name >= 0)
                        {
                            fmt::format_to(out, " as ");
                            render_node(av, out, handler.name, indent,
                                        cl::ExpressionPrecedence::Lowest);
                        }
                    }
                    fmt::format_to(out, ":\n");
                    render_node(av, out, handler.body, indent + 1,
                                cl::ExpressionPrecedence::Lowest);
                    break;
                }

            case cl::AstNodeKind::STATEMENT_ELSE_HANDLER:
                emit_indent(out, indent);
                fmt::format_to(out, "else:\n");
                render_node(av, out, children[0], indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                break;

            case cl::AstNodeKind::STATEMENT_FINALLY_HANDLER:
                emit_indent(out, indent);
                fmt::format_to(out, "finally:\n");
                render_node(av, out, children[0], indent + 1,
                            cl::ExpressionPrecedence::Lowest);
                break;

            case cl::AstNodeKind::STATEMENT_RETURN:
                emit_indent(out, indent);
                fmt::format_to(out, "return");
                if(children.size() > 0)
                {
                    fmt::format_to(out, " ");
                    render_node(av, out, children[0], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "\n");
                break;

            case cl::AstNodeKind::STATEMENT_RAISE:
                emit_indent(out, indent);
                fmt::format_to(out, "raise");
                if(children.size() > 0)
                {
                    fmt::format_to(out, " ");
                    render_node(av, out, children[0], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "\n");
                break;

            case cl::AstNodeKind::STATEMENT_IMPORT:
                emit_indent(out, indent);
                fmt::format_to(out, "import ");
                for(size_t child_offset = 0; child_offset < children.size();
                    ++child_offset)
                {
                    if(child_offset > 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[child_offset], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "\n");
                break;

            case cl::AstNodeKind::STATEMENT_IMPORT_FROM:
                {
                    emit_indent(out, indent);
                    fmt::format_to(out, "from ");
                    int64_t level = av.constants[children[0]].value().get_smi();
                    for(int64_t dot_idx = 0; dot_idx < level; ++dot_idx)
                    {
                        fmt::format_to(out, ".");
                    }
                    fmt::format_to(
                        out, "{} import ",
                        narrow_wstring_view_ast(string_as_wchar_t(
                            ast_print_string_constant(av, node_idx))));
                    for(size_t child_offset = 1; child_offset < children.size();
                        ++child_offset)
                    {
                        if(child_offset > 1)
                        {
                            fmt::format_to(out, ", ");
                        }
                        render_node(av, out, children[child_offset], indent,
                                    cl::ExpressionPrecedence::Lowest);
                    }
                    fmt::format_to(out, "\n");
                    break;
                }

            case cl::AstNodeKind::IMPORT_ALIAS:
                {
                    std::string import_name =
                        narrow_wstring_view_ast(string_as_wchar_t(
                            ast_print_string_constant(av, node_idx)));
                    std::string store_name =
                        narrow_wstring_view_ast(string_as_wchar_t(
                            ast_print_string_constant(av, children[0])));
                    fmt::format_to(out, "{}", import_name);
                    if(children.size() > 1)
                    {
                        fmt::format_to(out, " as {}", store_name);
                    }
                    break;
                }

            case cl::AstNodeKind::IMPORT_STAR:
                fmt::format_to(out, "*");
                break;

            case cl::AstNodeKind::STATEMENT_PASS:
                emit_indent(out, indent);
                fmt::format_to(out, "pass\n");
                break;
            case cl::AstNodeKind::STATEMENT_DEL:
                emit_indent(out, indent);
                fmt::format_to(out, "del ");
                for(size_t i = 0; i < children.size(); ++i)
                {
                    if(i != 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[i], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "\n");
                break;
            case cl::AstNodeKind::STATEMENT_ASSERT:
                emit_indent(out, indent);
                fmt::format_to(out, "assert ");
                render_node(av, out, children[0], indent,
                            cl::ExpressionPrecedence::Lowest);
                if(children.size() == 2)
                {
                    fmt::format_to(out, ", ");
                    render_node(av, out, children[1], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "\n");
                break;
            case cl::AstNodeKind::STATEMENT_BREAK:
                emit_indent(out, indent);
                fmt::format_to(out, "break\n");
                break;
            case cl::AstNodeKind::STATEMENT_CONTINUE:
                emit_indent(out, indent);
                fmt::format_to(out, "continue\n");
                break;

            case cl::AstNodeKind::STATEMENT_NONLOCAL:
            case cl::AstNodeKind::STATEMENT_GLOBAL:
                emit_indent(out, indent);
                if(kind.node_kind == cl::AstNodeKind::STATEMENT_NONLOCAL)
                {
                    fmt::format_to(out, "nonlocal ");
                }
                else
                {
                    fmt::format_to(out, "global ");
                }
                for(size_t i = 0; i < children.size(); ++i)
                {
                    if(i != 0)
                    {
                        fmt::format_to(out, ", ");
                    }
                    render_node(av, out, children[i], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                fmt::format_to(out, "\n");
                break;

            case cl::AstNodeKind::STATEMENT_SEQUENCE:
                for(size_t i = 0; i < children.size(); ++i)
                {
                    render_node(av, out, children[i], indent,
                                cl::ExpressionPrecedence::Lowest);
                }
                break;
        }

        if(needs_parentheses)
        {
            fmt::format_to(out, ")");
        }
    }

    template <typename FormatContext>
    auto format(const cl::AstVector &tv, FormatContext &ctx) const
        -> decltype(ctx.out())
    {
        auto &&out = ctx.out();
        render_node(tv, out, tv.root_node, 0, cl::ExpressionPrecedence::Lowest);
        return out;
    }
};

#endif  // CL_AST_PRINT_H
