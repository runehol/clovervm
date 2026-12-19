#ifndef CL_AST_H
#define CL_AST_H

#include "object_model/member.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <absl/container/inlined_vector.h>
#include <cassert>
#include <cstdint>
#include <iosfwd>
#include <span>
#include <vector>

namespace cl
{
    struct CompilationUnit;

    enum class AstNodeKind : uint8_t
    {
        STATEMENT_FUNCTION_DEF,
        STATEMENT_IF,
        STATEMENT_CLASS_DEF,
        STATEMENT_WITH,
        WITH_ITEM,
        STATEMENT_FOR,
        STATEMENT_TRY,
        STATEMENT_EXCEPT_HANDLER,
        STATEMENT_ELSE_HANDLER,
        STATEMENT_FINALLY_HANDLER,
        STATEMENT_WHILE,
        // STATEMENT_MATCH,
        STATEMENT_RETURN,
        STATEMENT_IMPORT,
        STATEMENT_IMPORT_FROM,
        STATEMENT_RAISE,
        STATEMENT_PASS,
        STATEMENT_DEL,
        // STATEMENT_YIELD,
        STATEMENT_ASSERT,
        STATEMENT_BREAK,
        STATEMENT_CONTINUE,
        STATEMENT_GLOBAL,
        STATEMENT_NONLOCAL,
        STATEMENT_SEQUENCE,
        STATEMENT_ASSIGN,
        // The node kind encodes CPython's AnnAssign.simple distinction.
        STATEMENT_ANN_ASSIGN_SIMPLE,  // Target is an unparenthesized name.
        STATEMENT_ANN_ASSIGN_NON_SIMPLE,
        STATEMENT_EXPRESSION,
        IMPORT_ALIAS,
        IMPORT_STAR,
        PARAMETER_SIGNATURE,
        PARAMETER_SEQUENCE,
        PARAMETER,
        PARAMETER_VARARGS,
        PARAMETER_KWARGS,
        DECORATOR_SEQUENCE,
        CALL_ARGUMENT_POSITIONAL,
        CALL_ARGUMENT_STARRED,
        // None name denotes **mapping, matching CPython keyword(arg=None).
        CALL_ARGUMENT_KEYWORD,
        EXPRESSION_TUPLE,
        EXPRESSION_LIST,
        EXPRESSION_DICT,
        EXPRESSION_ASSIGN,
        EXPRESSION_BINARY,
        EXPRESSION_UNARY,
        EXPRESSION_LITERAL,
        EXPRESSION_VARIABLE_REFERENCE,
        EXPRESSION_COMPARISON,  // n-children comparison sequence with a 1 LHS
                                // and 1..n-1 comparison fragments
        EXPRESSION_COMPARISON_FRAGMENT,
        EXPRESSION_SHORTCUTTING_BINARY,
        // Matches CPython Lambda(args, body).
        EXPRESSION_LAMBDA,
        // Matches CPython IfExp(test, body, orelse); children use that order.
        EXPRESSION_IF,
        EXPRESSION_CALL,
        EXPRESSION_ATTRIBUTE,
        EXPRESSION_SLICE,
    };

    constexpr bool is_expression(AstNodeKind k)
    {
        switch(k)
        {
            case AstNodeKind::STATEMENT_FUNCTION_DEF:
            case AstNodeKind::STATEMENT_IF:
            case AstNodeKind::STATEMENT_CLASS_DEF:
            case AstNodeKind::STATEMENT_WITH:
            case AstNodeKind::WITH_ITEM:
            case AstNodeKind::STATEMENT_FOR:
            case AstNodeKind::STATEMENT_TRY:
            case AstNodeKind::STATEMENT_EXCEPT_HANDLER:
            case AstNodeKind::STATEMENT_ELSE_HANDLER:
            case AstNodeKind::STATEMENT_FINALLY_HANDLER:
            case AstNodeKind::STATEMENT_WHILE:
            case AstNodeKind::STATEMENT_RETURN:
            case AstNodeKind::STATEMENT_IMPORT:
            case AstNodeKind::STATEMENT_IMPORT_FROM:
            case AstNodeKind::STATEMENT_RAISE:
            case AstNodeKind::STATEMENT_PASS:
            case AstNodeKind::STATEMENT_DEL:
            case AstNodeKind::STATEMENT_ASSERT:
            case AstNodeKind::STATEMENT_BREAK:
            case AstNodeKind::STATEMENT_CONTINUE:
            case AstNodeKind::STATEMENT_GLOBAL:
            case AstNodeKind::STATEMENT_NONLOCAL:
            case AstNodeKind::STATEMENT_SEQUENCE:
            case AstNodeKind::STATEMENT_ASSIGN:
            case AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE:
            case AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE:
            case AstNodeKind::STATEMENT_EXPRESSION:
            case AstNodeKind::IMPORT_ALIAS:
            case AstNodeKind::IMPORT_STAR:
            case AstNodeKind::PARAMETER_SIGNATURE:
            case AstNodeKind::PARAMETER_SEQUENCE:
            case AstNodeKind::PARAMETER:
            case AstNodeKind::PARAMETER_VARARGS:
            case AstNodeKind::PARAMETER_KWARGS:
            case AstNodeKind::DECORATOR_SEQUENCE:
            case AstNodeKind::CALL_ARGUMENT_POSITIONAL:
            case AstNodeKind::CALL_ARGUMENT_STARRED:
            case AstNodeKind::CALL_ARGUMENT_KEYWORD:
                return false;
            case AstNodeKind::EXPRESSION_TUPLE:
            case AstNodeKind::EXPRESSION_LIST:
            case AstNodeKind::EXPRESSION_DICT:
            case AstNodeKind::EXPRESSION_ASSIGN:
            case AstNodeKind::EXPRESSION_BINARY:
            case AstNodeKind::EXPRESSION_UNARY:
            case AstNodeKind::EXPRESSION_LITERAL:
            case AstNodeKind::EXPRESSION_VARIABLE_REFERENCE:
            case AstNodeKind::EXPRESSION_COMPARISON:
            case AstNodeKind::EXPRESSION_COMPARISON_FRAGMENT:
            case AstNodeKind::EXPRESSION_SHORTCUTTING_BINARY:
            case AstNodeKind::EXPRESSION_LAMBDA:
            case AstNodeKind::EXPRESSION_IF:
            case AstNodeKind::EXPRESSION_CALL:
            case AstNodeKind::EXPRESSION_ATTRIBUTE:
            case AstNodeKind::EXPRESSION_SLICE:
                return true;
        }
        return false;
    }

    enum class AstOperatorKind : uint8_t
    {
        NOP,
        DOT,
        SUBSCRIPT,

        ADD,
        SUBTRACT,
        MULTIPLY,
        DIVIDE,
        INT_DIVIDE,
        MATMULT,
        POWER,
        LEFTSHIFT,
        RIGHTSHIFT,
        MODULO,
        BITWISE_OR,
        BITWISE_AND,
        BITWISE_XOR,

        EQUAL,
        NOT_EQUAL,
        LESS,
        LESS_EQUAL,
        GREATER,
        GREATER_EQUAL,
        IS,
        IS_NOT,
        IN,
        NOT_IN,

        SHORTCUTTING_AND,
        SHORTCUTTING_OR,

        NOT,
        NEGATE,
        PLUS,
        BITWISE_NOT,

        // literal expressions
        NUMBER,
        STRING,
        BYTES,
        NONE,
        TRUE,
        FALSE,
        ELLIPSIS,
    };
    constexpr static size_t AstOperatorKindSize =
        size_t(AstOperatorKind::ELLIPSIS) + 1;

    const char *to_string(AstNodeKind t);
    std::ostream &operator<<(std::ostream &o, AstNodeKind t);
    const char *to_string(AstOperatorKind t);
    std::ostream &operator<<(std::ostream &o, AstOperatorKind t);

    struct AstKind
    {
        constexpr AstKind(AstNodeKind _node_kind,
                          AstOperatorKind _operator_kind = AstOperatorKind::NOP)
            : node_kind(_node_kind), operator_kind(_operator_kind)
        {
        }

        constexpr bool operator==(AstKind o) const
        {
            return node_kind == o.node_kind && operator_kind == o.operator_kind;
        }

        AstNodeKind node_kind;
        AstOperatorKind operator_kind;
    };

    enum class ExpressionPrecedence : uint32_t
    {
        Lowest,
        Lambda,
        Conditional,
        Disjunction,
        Conjunction,
        Inversion,
        Comparison,
        BitwiseOr,
        BitwiseXor,
        BitwiseAnd,
        Shift,
        Sum,
        Term,
        Factor,
        Power,
        Await,
        Primary,
        Atom
    };

    constexpr ExpressionPrecedence next(ExpressionPrecedence p)
    {
        return ExpressionPrecedence(uint32_t(p) + 1);
    }

    constexpr ExpressionPrecedence precedence_for_kind(AstKind k)
    {
        if(k.node_kind == AstNodeKind::EXPRESSION_LAMBDA)
        {
            return ExpressionPrecedence::Lambda;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_IF)
        {
            return ExpressionPrecedence::Conditional;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_COMPARISON)
        {
            return ExpressionPrecedence::Comparison;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_VARIABLE_REFERENCE)
        {
            return ExpressionPrecedence::Atom;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_LIST)
        {
            return ExpressionPrecedence::Atom;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_DICT)
        {
            return ExpressionPrecedence::Atom;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_CALL)
        {
            return ExpressionPrecedence::Primary;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_ATTRIBUTE)
        {
            return ExpressionPrecedence::Primary;
        }
        else if(k.node_kind == AstNodeKind::EXPRESSION_SLICE)
        {
            return ExpressionPrecedence::Lowest;
        }
        switch(k.operator_kind)
        {
            case AstOperatorKind::NOP:
                return ExpressionPrecedence::Lowest;

            case AstOperatorKind::SHORTCUTTING_OR:
                return ExpressionPrecedence::Disjunction;

            case AstOperatorKind::SHORTCUTTING_AND:
                return ExpressionPrecedence::Conjunction;

            case AstOperatorKind::NOT:
                return ExpressionPrecedence::Inversion;

            case AstOperatorKind::EQUAL:
            case AstOperatorKind::NOT_EQUAL:
            case AstOperatorKind::LESS:
            case AstOperatorKind::LESS_EQUAL:
            case AstOperatorKind::GREATER:
            case AstOperatorKind::GREATER_EQUAL:
            case AstOperatorKind::IS:
            case AstOperatorKind::IS_NOT:
            case AstOperatorKind::IN:
            case AstOperatorKind::NOT_IN:
                return ExpressionPrecedence::Comparison;

            case AstOperatorKind::BITWISE_OR:
                return ExpressionPrecedence::BitwiseOr;
            case AstOperatorKind::BITWISE_AND:
                return ExpressionPrecedence::BitwiseAnd;
            case AstOperatorKind::BITWISE_XOR:
                return ExpressionPrecedence::BitwiseXor;

            case AstOperatorKind::LEFTSHIFT:
            case AstOperatorKind::RIGHTSHIFT:
                return ExpressionPrecedence::Shift;

            case AstOperatorKind::ADD:
            case AstOperatorKind::SUBTRACT:
                return ExpressionPrecedence::Sum;

            case AstOperatorKind::MULTIPLY:
            case AstOperatorKind::DIVIDE:
            case AstOperatorKind::INT_DIVIDE:
            case AstOperatorKind::MATMULT:
            case AstOperatorKind::MODULO:
                return ExpressionPrecedence::Term;

            case AstOperatorKind::NEGATE:
            case AstOperatorKind::PLUS:
            case AstOperatorKind::BITWISE_NOT:
                return ExpressionPrecedence::Factor;

            case AstOperatorKind::POWER:
                return ExpressionPrecedence::Power;

            case AstOperatorKind::DOT:
            case AstOperatorKind::SUBSCRIPT:
                return ExpressionPrecedence::Primary;

            case AstOperatorKind::NUMBER:
            case AstOperatorKind::STRING:
            case AstOperatorKind::BYTES:
            case AstOperatorKind::NONE:
            case AstOperatorKind::TRUE:
            case AstOperatorKind::FALSE:
            case AstOperatorKind::ELLIPSIS:
                return ExpressionPrecedence::Atom;
        }
        return ExpressionPrecedence::Atom;
    }

    using AstChildren = absl::InlinedVector<int32_t, 4>;

    struct AstTryStatement
    {
        // Borrows the except handler indices from the try node's children.
        std::span<const int32_t> handlers;
        int32_t body;
        int32_t else_body = -1;
        int32_t finally_body = -1;
    };

    struct AstExceptHandler
    {
        int32_t type = -1;
        int32_t name = -1;
        int32_t body;
    };

    class AstVector
    {
    public:
        AstVector(const CompilationUnit *_compilation_unit)
            : compilation_unit(_compilation_unit)
        {
        }

        const CompilationUnit *compilation_unit;

        std::vector<AstKind> kinds;
        std::vector<uint32_t> source_offsets;
        std::vector<AstChildren> children;
        std::vector<Member<Value>> constants;

        int32_t root_node = -1;

        AstTryStatement try_statement(int32_t node_idx) const
        {
            assert(kinds[node_idx].node_kind == AstNodeKind::STATEMENT_TRY);
            std::span<const int32_t> nodes = children[node_idx];
            assert(nodes.size() >= 2);
            AstTryStatement result{nodes.subspan(1), nodes.front()};

            auto take_trailing_body = [&](AstNodeKind kind) -> int32_t {
                if(result.handlers.empty() ||
                   kinds[result.handlers.back()].node_kind != kind)
                    return -1;

                const auto &wrapper = children[result.handlers.back()];
                assert(wrapper.size() == 1);
                result.handlers =
                    result.handlers.first(result.handlers.size() - 1);
                return wrapper.front();
            };

            result.finally_body =
                take_trailing_body(AstNodeKind::STATEMENT_FINALLY_HANDLER);
            result.else_body =
                take_trailing_body(AstNodeKind::STATEMENT_ELSE_HANDLER);
            assert(!result.handlers.empty() ||
                   (result.finally_body >= 0 && result.else_body < 0));
            return result;
        }

        AstExceptHandler except_handler(int32_t node_idx) const
        {
            assert(kinds[node_idx].node_kind ==
                   AstNodeKind::STATEMENT_EXCEPT_HANDLER);
            const auto &nodes = children[node_idx];
            assert(nodes.size() >= 1 && nodes.size() <= 3);
            return {.type = nodes.size() >= 2 ? nodes[0] : -1,
                    .name = nodes.size() == 3 ? nodes[1] : -1,
                    .body = nodes.back()};
        }

        std::span<const int32_t> definition_decorators(int32_t node_idx) const
        {
            assert(kinds[node_idx].node_kind ==
                       AstNodeKind::STATEMENT_FUNCTION_DEF ||
                   kinds[node_idx].node_kind ==
                       AstNodeKind::STATEMENT_CLASS_DEF);
            const auto &definition = children[node_idx];
            if(definition.size() == 2)
                return {};
            return children[definition[2]];
        }

        size_t size() const
        {
            assert(kinds.size() == source_offsets.size());
            assert(kinds.size() == children.size());
            assert(kinds.size() == constants.size());
            return kinds.size();
        }

        int32_t emplace_back(AstKind kind, uint32_t source_offset, int32_t lhs,
                             int32_t rhs)
        {
            int32_t idx = size();
            AstChildren ch;
            ch.push_back(lhs);
            ch.push_back(rhs);

            kinds.push_back(kind);
            source_offsets.push_back(source_offset);
            children.emplace_back(ch);
            constants.emplace_back(Value::None());
            return idx;
        }

        int32_t emplace_back(AstKind kind, uint32_t source_offset, int32_t lhs)
        {
            int32_t idx = size();
            AstChildren ch;
            ch.push_back(lhs);

            kinds.push_back(kind);
            source_offsets.push_back(source_offset);
            children.emplace_back(ch);
            constants.emplace_back(Value::None());
            return idx;
        }

        int32_t emplace_back(AstKind kind, uint32_t source_offset,
                             Value constant)
        {
            int32_t idx = size();

            kinds.push_back(kind);
            source_offsets.push_back(source_offset);
            children.emplace_back();
            constants.emplace_back(constant);
            return idx;
        }

        template <typename T>
        int32_t emplace_back(AstKind kind, uint32_t source_offset,
                             TValue<T> constant)
        {
            return emplace_back(kind, source_offset, constant.raw_value());
        }

        int32_t emplace_back(AstKind kind, uint32_t source_offset,
                             AstChildren child_vec,
                             Value constant = Value::None())
        {
            int32_t idx = size();
            kinds.push_back(kind);
            source_offsets.push_back(source_offset);
            children.emplace_back(child_vec);
            constants.emplace_back(constant);
            return idx;
        }

        template <typename T>
        int32_t emplace_back(AstKind kind, uint32_t source_offset,
                             AstChildren child_vec, TValue<T> constant)
        {
            return emplace_back(kind, source_offset, child_vec,
                                constant.raw_value());
        }
    };

}  // namespace cl

#endif  // CL_AST_H
