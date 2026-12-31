#include "compiler/parser.h"

#include "builtin_types/bytes.h"
#include "builtin_types/float.h"
#include "builtin_types/int.h"
#include "builtin_types/num_parse.h"
#include "compiler/ast.h"
#include "compiler/compilation_unit.h"
#include "compiler/token.h"
#include "compiler/tokenizer.h"
#include "runtime/fatal.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <cstdint>
#include <iomanip>
#include <locale>
#include <span>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace cl
{
    template <typename T>
    static Expected<T> raise_parse_exception(ThreadState *thread,
                                             const wchar_t *type_name,
                                             std::wstring message)
    {
        return Expected<T>::raise_exception(thread, type_name, message.c_str());
    }

    static double parse_float_literal(std::wstring_view token)
    {
        if(auto value = try_parse_float(token))
        {
            return *value;
        }
        fatal("tokenizer accepted invalid float literal");
    }

    static bool is_hex_digit(wchar_t c)
    {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') ||
               (c >= L'A' && c <= L'F');
    }

    static int hex_value(wchar_t c)
    {
        if(c >= L'0' && c <= L'9')
        {
            return c - L'0';
        }
        if(c >= L'a' && c <= L'f')
        {
            return 10 + (c - L'a');
        }
        return 10 + (c - L'A');
    }

    struct LiteralPrefix
    {
        size_t length = 0;
        bool is_raw = false;
        bool is_bytes = false;
    };

    static LiteralPrefix parse_literal_prefix(std::wstring_view token)
    {
        LiteralPrefix prefix;
        while(prefix.length < token.size())
        {
            wchar_t c = token[prefix.length];
            if(c == L'r' || c == L'R')
            {
                prefix.is_raw = true;
                ++prefix.length;
            }
            else if(c == L'u' || c == L'U')
            {
                ++prefix.length;
            }
            else if(c == L'b' || c == L'B')
            {
                prefix.is_bytes = true;
                ++prefix.length;
            }
            else
            {
                break;
            }
        }
        return prefix;
    }

    static Expected<std::wstring_view>
    string_literal_body(ThreadState *thread, std::wstring_view token,
                        size_t prefix_len, std::wstring &normalized_body)
    {
        if(prefix_len >= token.size())
        {
            return Expected<std::wstring_view>::raise_exception(
                thread, L"SyntaxError", L"Invalid string literal");
        }

        wchar_t quote = token[prefix_len];
        if(quote != L'\'' && quote != L'"')
        {
            return Expected<std::wstring_view>::raise_exception(
                thread, L"SyntaxError", L"Invalid string literal");
        }
        size_t quote_len = 1;
        if(prefix_len + 2 < token.size() && token[prefix_len + 1] == quote &&
           token[prefix_len + 2] == quote)
        {
            quote_len = 3;
        }
        if(token.size() < prefix_len + quote_len * 2)
        {
            return Expected<std::wstring_view>::raise_exception(
                thread, L"SyntaxError", L"Invalid string literal");
        }
        for(size_t i = 0; i < quote_len; ++i)
        {
            if(token[token.size() - quote_len + i] != quote)
            {
                return Expected<std::wstring_view>::raise_exception(
                    thread, L"SyntaxError", L"Invalid string literal");
            }
        }
        std::wstring_view body = token.substr(
            prefix_len + quote_len, token.size() - prefix_len - quote_len * 2);
        // Preserve the source spelling for token offsets and diagnostics.
        if(quote_len == 1 && body.find(L'\r') != std::wstring_view::npos)
        {
            normalized_body.reserve(body.size());
            for(size_t i = 0; i < body.size(); ++i)
            {
                wchar_t c = body[i];
                if(c == L'\r')
                {
                    c = L'\n';
                    if(i + 1 < body.size() && body[i + 1] == L'\n')
                    {
                        ++i;
                    }
                }
                normalized_body.push_back(c);
            }
            body = normalized_body;
        }
        return Expected<std::wstring_view>::ok(body);
    }

    [[nodiscard]] static Expected<void>
    append_python_string_literal(ThreadState *thread, std::wstring_view body,
                                 LiteralPrefix prefix, std::wstring &out)
    {
        if(prefix.is_raw)
        {
            out.append(body);
            return Expected<void>::ok();
        }

        if(out.empty())
        {
            out.reserve(body.size());
        }
        for(size_t i = 0; i < body.size(); ++i)
        {
            wchar_t c = body[i];
            if(c != L'\\')
            {
                out.push_back(c);
                continue;
            }

            if(i + 1 >= body.size())
            {
                return Expected<void>::raise_exception(
                    thread, L"SyntaxError",
                    L"Invalid escape in string literal");
            }

            wchar_t esc = body[++i];
            switch(esc)
            {
                case L'\n':
                    break;
                case L'\\':
                    out.push_back(L'\\');
                    break;
                case L'\'':
                    out.push_back(L'\'');
                    break;
                case L'"':
                    out.push_back(L'"');
                    break;
                case L'a':
                    out.push_back(L'\a');
                    break;
                case L'b':
                    out.push_back(L'\b');
                    break;
                case L'f':
                    out.push_back(L'\f');
                    break;
                case L'n':
                    out.push_back(L'\n');
                    break;
                case L'r':
                    out.push_back(L'\r');
                    break;
                case L't':
                    out.push_back(L'\t');
                    break;
                case L'v':
                    out.push_back(L'\v');
                    break;
                case L'x':
                    {
                        if(i + 2 >= body.size() || !is_hex_digit(body[i + 1]) ||
                           !is_hex_digit(body[i + 2]))
                        {
                            return Expected<void>::raise_exception(
                                thread, L"SyntaxError",
                                L"Invalid \\x escape in string literal");
                        }
                        int value = (hex_value(body[i + 1]) << 4) +
                                    hex_value(body[i + 2]);
                        out.push_back(static_cast<wchar_t>(value));
                        i += 2;
                        break;
                    }
                case L'u':
                case L'U':
                    {
                        size_t digits = esc == L'u' ? 4 : 8;
                        if(i + digits >= body.size())
                        {
                            return Expected<void>::raise_exception(
                                thread, L"SyntaxError",
                                L"Invalid unicode escape in string literal");
                        }
                        uint32_t value = 0;
                        for(size_t j = 1; j <= digits; ++j)
                        {
                            wchar_t h = body[i + j];
                            if(!is_hex_digit(h))
                            {
                                return Expected<void>::raise_exception(
                                    thread, L"SyntaxError",
                                    L"Invalid unicode escape "
                                    L"in string literal");
                            }
                            value = (value << 4) + hex_value(h);
                        }
                        out.push_back(static_cast<wchar_t>(value));
                        i += digits;
                        break;
                    }
                default:
                    if(esc >= L'0' && esc <= L'7')
                    {
                        int value = esc - L'0';
                        size_t consumed = 0;
                        while(consumed < 2 && i + 1 < body.size() &&
                              body[i + 1] >= L'0' && body[i + 1] <= L'7')
                        {
                            value = value * 8 + (body[i + 1] - L'0');
                            ++i;
                            ++consumed;
                        }
                        out.push_back(static_cast<wchar_t>(value & 0xFF));
                    }
                    else
                    {
                        out.push_back(L'\\');
                        out.push_back(esc);
                    }
                    break;
            }
        }
        return Expected<void>::ok();
    }

    [[nodiscard]] static Expected<void>
    append_python_bytes_literal(ThreadState *thread, std::wstring_view body,
                                LiteralPrefix prefix, std::vector<uint8_t> &out)
    {
        if(out.empty())
        {
            out.reserve(body.size());
        }
        for(size_t i = 0; i < body.size(); ++i)
        {
            wchar_t c = body[i];
            if(c != L'\\' || prefix.is_raw)
            {
                if(c > 0x7f)
                {
                    return Expected<void>::raise_exception(
                        thread, L"SyntaxError",
                        L"bytes can only contain ASCII literal characters");
                }
                out.push_back(static_cast<uint8_t>(c));
                continue;
            }

            if(i + 1 >= body.size())
            {
                return Expected<void>::raise_exception(
                    thread, L"SyntaxError", L"Invalid escape in bytes literal");
            }

            wchar_t esc = body[++i];
            switch(esc)
            {
                case L'\n':
                    break;
                case L'\\':
                    out.push_back('\\');
                    break;
                case L'\'':
                    out.push_back('\'');
                    break;
                case L'"':
                    out.push_back('"');
                    break;
                case L'a':
                    out.push_back('\a');
                    break;
                case L'b':
                    out.push_back('\b');
                    break;
                case L'f':
                    out.push_back('\f');
                    break;
                case L'n':
                    out.push_back('\n');
                    break;
                case L'r':
                    out.push_back('\r');
                    break;
                case L't':
                    out.push_back('\t');
                    break;
                case L'v':
                    out.push_back('\v');
                    break;
                case L'x':
                    {
                        if(i + 2 >= body.size() || !is_hex_digit(body[i + 1]) ||
                           !is_hex_digit(body[i + 2]))
                        {
                            return Expected<void>::raise_exception(
                                thread, L"SyntaxError",
                                L"Invalid \\x escape in bytes literal");
                        }
                        int value = (hex_value(body[i + 1]) << 4) +
                                    hex_value(body[i + 2]);
                        out.push_back(static_cast<uint8_t>(value));
                        i += 2;
                        break;
                    }
                default:
                    if(esc >= L'0' && esc <= L'7')
                    {
                        int value = esc - L'0';
                        size_t consumed = 0;
                        while(consumed < 2 && i + 1 < body.size() &&
                              body[i + 1] >= L'0' && body[i + 1] <= L'7')
                        {
                            value = value * 8 + (body[i + 1] - L'0');
                            ++i;
                            ++consumed;
                        }
                        out.push_back(static_cast<uint8_t>(value & 0xFF));
                    }
                    else
                    {
                        if(esc > 0x7f)
                        {
                            return Expected<void>::raise_exception(
                                thread, L"SyntaxError",
                                L"bytes can only contain ASCII literal "
                                L"characters");
                        }
                        out.push_back('\\');
                        out.push_back(static_cast<uint8_t>(esc));
                    }
                    break;
            }
        }
        return Expected<void>::ok();
    }

    class Parser
    {
    public:
        Parser(ThreadState *thread, const TokenVector &_token_vec,
               StartRule _start_rule,
               CompileContinuationInfo *_compile_continuation_info)
            : thread(thread), vm(*thread->get_machine()), token_vec(_token_vec),
              ast(token_vec.compilation_unit),
              compile_continuation_info(_compile_continuation_info),
              start_rule(_start_rule)
        {
            if(compile_continuation_info != nullptr)
            {
                *compile_continuation_info = CompileContinuationInfo{};
            }
        }

        Expected<AstVector> parse()
        {
            switch(start_rule)
            {
                case StartRule::File:
                    ast.root_node = CL_TRY(file());
                    break;
                case StartRule::Interactive:
                    ast.root_node = CL_TRY(interactive());
                    break;
                case StartRule::Eval:
                    ast.root_node = CL_TRY(eval());
                    break;
                case StartRule::FuncType:
                    break;
                case StartRule::FString:
                    break;
            }

            return Expected<AstVector>::ok(std::move(ast));
        }

    private:
        ThreadState *const thread;
        VirtualMachine &vm;
        const TokenVector &token_vec;
        AstVector ast;
        CompileContinuationInfo *compile_continuation_info;
        StartRule start_rule;
        size_t token_pos = 0;
        uint32_t indentation_level = 0;

        Token peek()
        {
            assert(token_pos < token_vec.size());
            return token_vec.tokens[token_pos];
        };

        Token peek2()
        {
            size_t pos2 = token_pos + 1;
            if(pos2 < token_vec.size())
                return token_vec.tokens[pos2];
            return Token::ENDMARKER;
        };

        Token advance()
        {
            assert(token_pos < token_vec.size());
            Token token = token_vec.tokens[token_pos++];
            update_indentation_level(token);
            return token;
        };

        uint32_t source_pos_and_advance()
        {
            assert(token_pos < token_vec.size());
            uint32_t source_pos = token_vec.source_offsets[token_pos];
            update_indentation_level(token_vec.tokens[token_pos]);
            ++token_pos;
            return source_pos;
        }

        Expected<void> consume(Token expected)
        {
            uint32_t previous_indentation_level = indentation_level;
            uint32_t source_pos = source_pos_for_token();
            Token actual = advance();
            if(expected != actual)
            {
                if(is_tokenizer_error(actual))
                {
                    return raise_parse_error_for_tokenizer_error<void>(
                        actual, source_pos, previous_indentation_level);
                }
                std::wstring message =
                    expected_token_message(expected, actual, source_pos);
                if(expected == Token::INDENT &&
                   (actual == Token::ENDMARKER || actual == Token::DEDENT))
                {
                    return raise_parse_error<void>(
                        {std::move(message), true,
                         previous_indentation_level + 1});
                }
                return raise_parse_error<void>({std::move(message)});
            }
            return Expected<void>::ok();
        }

        bool match(Token expected)
        {
            Token actual = peek();
            if(actual == expected)
            {
                (void)advance();
                return true;
            }
            return false;
        }

        uint32_t source_pos_for_token()
        {
            return token_vec.source_offsets[token_pos];
        }

        uint32_t source_pos_for_previous_token()
        {
            return token_vec.source_offsets[token_pos - 1];
        }

        bool is_at_end() { return peek() == Token::ENDMARKER; }

        static bool is_tokenizer_error(Token token)
        {
            return token == Token::ERRORTOKEN_INVALID_CHARACTER ||
                   token == Token::ERRORTOKEN_UNTERMINATED_STRING ||
                   token == Token::ERRORTOKEN_UNTERMINATED_TRIPLE_STRING ||
                   token == Token::ERRORTOKEN_OPEN_BRACKET_EOF ||
                   token == Token::ERRORTOKEN_INVALID_LINE_JOIN ||
                   token == Token::ERRORTOKEN_LINE_JOIN_EOF ||
                   token == Token::ERRORTOKEN_STRING_LINE_JOIN_EOF ||
                   token == Token::ERRORTOKEN_INVALID_STRING_PREFIX ||
                   token == Token::ERRORTOKEN_INVALID_NUMBER_LITERAL;
        }

        std::wstring expected_token_message(Token expected, Token actual,
                                            uint32_t source_pos)
        {
            std::wstring message = L"Expected token ";
            message += to_wstring(expected);
            message += L", got ";
            message += to_wstring(actual);
            message += format_error_context(source_pos);
            return message;
        }

        std::wstring unexpected_token_message(Token token, uint32_t source_pos)
        {
            std::wstring message = L"Unexpected token ";
            message += to_wstring(token);
            message += format_error_context(source_pos);
            return message;
        }

        struct ParseFailureDetails
        {
            std::wstring message;
            bool incomplete_input = false;
            uint32_t next_indentation_level = 0;
        };

        template <typename T>
        Expected<T> raise_parse_error(ParseFailureDetails details)
        {
            if(compile_continuation_info != nullptr)
            {
                compile_continuation_info->incomplete_input =
                    details.incomplete_input;
                compile_continuation_info->next_indentation_level =
                    details.next_indentation_level;
            }
            return raise_parse_exception<T>(thread, L"SyntaxError",
                                            std::move(details.message));
        }

        ParseFailureDetails parse_error_details_for_tokenizer_error(
            Token token, uint32_t source_pos, uint32_t error_indentation_level)
        {
            switch(token)
            {
                case Token::ERRORTOKEN_INVALID_CHARACTER:
                    return {invalid_character_message(source_pos) +
                            format_error_context(source_pos)};
                case Token::ERRORTOKEN_UNTERMINATED_STRING:
                    return {L"unterminated string literal" +
                            format_error_context(source_pos)};
                case Token::ERRORTOKEN_STRING_LINE_JOIN_EOF:
                    return {L"unterminated string literal" +
                                format_error_context(source_pos),
                            start_rule == StartRule::Interactive,
                            error_indentation_level};
                case Token::ERRORTOKEN_INVALID_STRING_PREFIX:
                    return {std::wstring(invalid_string_prefix_message(
                                *ast.compilation_unit, source_pos)) +
                            format_error_context(source_pos)};
                case Token::ERRORTOKEN_INVALID_NUMBER_LITERAL:
                    return {std::wstring(invalid_number_literal_message(
                                *ast.compilation_unit, source_pos)) +
                            format_error_context(source_pos)};
                case Token::ERRORTOKEN_UNTERMINATED_TRIPLE_STRING:
                    return {L"unterminated triple-quoted string "
                            L"literal" +
                                format_error_context(source_pos),
                            true, error_indentation_level};
                case Token::ERRORTOKEN_OPEN_BRACKET_EOF:
                    return {L"incomplete input" +
                                format_error_context(source_pos),
                            true, error_indentation_level};
                case Token::ERRORTOKEN_INVALID_LINE_JOIN:
                    return {L"unexpected character after line continuation "
                            L"character" +
                            format_error_context(source_pos)};
                case Token::ERRORTOKEN_LINE_JOIN_EOF:
                    return {L"unexpected EOF while parsing" +
                                format_error_context(source_pos),
                            true, error_indentation_level};
                default:
                    return {unexpected_token_message(token, source_pos)};
            }
        }

        template <typename T>
        Expected<T>
        raise_parse_error_for_tokenizer_error(Token token, uint32_t source_pos,
                                              uint32_t error_indentation_level)
        {
            return raise_parse_error<T>(parse_error_details_for_tokenizer_error(
                token, source_pos, error_indentation_level));
        }

        [[nodiscard]] Expected<void> propagate_tokenizer_error()
        {
            Token token = peek();
            if(is_tokenizer_error(token))
            {
                return raise_parse_error_for_tokenizer_error<void>(
                    token, source_pos_for_token(), indentation_level);
            }
            return Expected<void>::ok();
        }

        std::wstring invalid_character_message(uint32_t source_pos)
        {
            const std::wstring &source = ast.compilation_unit->source_code;
            uint32_t code_point =
                source_pos < source.size() ? source[source_pos] : 0;
            cl_wchar invalid_char = static_cast<cl_wchar>(code_point);

            std::wostringstream out;
            out.imbue(std::locale::classic());
            out << L"invalid character '" << invalid_char << L"' (U+"
                << std::uppercase << std::hex << std::setw(4)
                << std::setfill(L'0') << code_point << L")";
            return out.str();
        }

        void update_indentation_level(Token token)
        {
            if(token == Token::INDENT)
            {
                ++indentation_level;
            }
            else if(token == Token::DEDENT)
            {
                assert(indentation_level > 0);
                --indentation_level;
            }
        }

        std::wstring format_error_context(uint32_t source_pos)
        {
            auto [line, column] =
                ast.compilation_unit->get_line_column(source_pos);
            std::wstring_view line_view =
                ast.compilation_unit->get_line_view(source_pos);
            std::wstring snippet(line_view);
            static constexpr size_t max_snippet_len = 40;
            if(snippet.size() > max_snippet_len)
            {
                snippet.resize(max_snippet_len);
                snippet += L"...";
            }

            return L" at offset " + std::to_wstring(source_pos) + L" (line " +
                   std::to_wstring(line) + L", column " +
                   std::to_wstring(column) + L"), near \"" + snippet + L"\"";
        }

        Expected<int32_t> not_implemented(const wchar_t *construct_name)
        {
            std::wstring message = L"Not implemented: ";
            message += construct_name;
            message += L" (token ";
            message += to_wstring(peek());
            message += L")";
            message += format_error_context(source_pos_for_token());
            return Expected<int32_t>::raise_exception(thread, L"SyntaxError",
                                                      message.c_str());
        }

        // now the parser itself

        // helper to build sequences
        Expected<AstChildren>
        sequence_until_stop_token(int32_t initial,
                                  Expected<int32_t> (Parser::*parse_member)(),
                                  Token separator, Token stop)
        {
            AstChildren children;
            children.push_back(initial);
            while(match(separator))
            {
                if(peek() == stop)
                    break;

                int32_t member = CL_TRY((this->*parse_member)());
                children.push_back(member);
            }
            return Expected<AstChildren>::ok(std::move(children));
        }

        Expected<int32_t> block()
        {
            int32_t stmts = -1;
            if(match(Token::NEWLINE))
            {
                CL_TRY(consume(Token::INDENT));
                stmts = CL_TRY(statements());
                CL_TRY(consume(Token::DEDENT));
            }
            else
            {
                stmts = CL_TRY(simple_stmts());
            }
            return Expected<int32_t>::ok(stmts);
        }
        // expressions

        Expected<int32_t> star_expressions()
        {
            uint32_t tuple_start_pos = source_pos_for_token();
            int32_t result = CL_TRY(star_expression());
            if(peek() == Token::COMMA)
            {
                AstChildren children = CL_TRY(
                    sequence_until_stop_token(result, &Parser::star_expression,
                                              Token::COMMA, Token::NEWLINE));
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstNodeKind::EXPRESSION_TUPLE, tuple_start_pos, children));
            }
            else
            {
                return Expected<int32_t>::ok(result);
            }
        }

        Expected<int32_t> star_expression() { return expression(); }

        Expected<int32_t> expressions()
        {
            uint32_t tuple_start_pos = source_pos_for_token();
            int32_t result = CL_TRY(expression());
            if(peek() == Token::COMMA)
            {
                AstChildren children = CL_TRY(sequence_until_stop_token(
                    result, &Parser::expression, Token::COMMA, Token::NEWLINE));
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstNodeKind::EXPRESSION_TUPLE, tuple_start_pos, children));
            }
            else
            {
                return Expected<int32_t>::ok(result);
            }
        }

        Expected<int32_t> expression()
        {
            if(peek() == Token::LAMBDA)
            {
                return lambda_expression();
            }
            int32_t body = CL_TRY(disjunction());
            if(peek() != Token::IF)
            {
                return Expected<int32_t>::ok(body);
            }
            uint32_t source_pos = source_pos_and_advance();
            int32_t test = CL_TRY(disjunction());
            CL_TRY(consume(Token::ELSE));
            int32_t orelse = CL_TRY(expression());
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::EXPRESSION_IF, source_pos,
                                 AstChildren{test, body, orelse}));
        }

        Expected<int32_t> assignment_expression()
        {
            if(peek() != Token::NAME)
            {
                uint32_t source_pos = source_pos_for_token();
                std::wstring message =
                    expected_token_message(Token::NAME, peek(), source_pos);
                return Expected<int32_t>::raise_exception(
                    thread, L"SyntaxError", message.c_str());
            }
            if(string_for_name_token(*ast.compilation_unit,
                                     source_pos_for_token()) == L"__debug__")
            {
                return Expected<int32_t>::raise_exception(
                    thread, L"SyntaxError", L"cannot assign to __debug__");
            }
            int32_t lhs = CL_TRY(atom());  // smallest rule that just consumes a
                                           // name and makes a nice node for us
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::COLONEQUAL));
            int32_t rhs = CL_TRY(expression());
            return Expected<int32_t>::ok(ast.emplace_back(
                AstKind(AstNodeKind::EXPRESSION_ASSIGN, AstOperatorKind::NOP),
                source_pos, lhs, rhs));
        }

        Expected<int32_t> named_expression()
        {
            if(peek() == Token::NAME && peek2() == Token::COLONEQUAL)
            {
                return assignment_expression();
            }
            else
            {
                return expression();
            }
        }

        Expected<int32_t> disjunction()
        {
            int32_t lhs = CL_TRY(conjunction());
            if(peek() == Token::OR)
            {
                uint32_t source_pos = source_pos_and_advance();
                int32_t rhs = CL_TRY(disjunction());
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstKind(AstNodeKind::EXPRESSION_SHORTCUTTING_BINARY,
                            AstOperatorKind::SHORTCUTTING_OR),
                    source_pos, lhs, rhs));
            }
            else
            {
                return Expected<int32_t>::ok(lhs);
            }
        }

        Expected<int32_t> conjunction()
        {
            int32_t lhs = CL_TRY(inversion());
            if(peek() == Token::AND)
            {
                uint32_t source_pos = source_pos_and_advance();
                int32_t rhs = CL_TRY(conjunction());
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstKind(AstNodeKind::EXPRESSION_SHORTCUTTING_BINARY,
                            AstOperatorKind::SHORTCUTTING_AND),
                    source_pos, lhs, rhs));
            }
            else
            {
                return Expected<int32_t>::ok(lhs);
            }
        }

        Expected<int32_t> inversion()
        {
            if(match(Token::NOT))
            {
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstKind(AstNodeKind::EXPRESSION_UNARY,
                            AstOperatorKind::NOT),
                    source_pos_for_previous_token(), CL_TRY(inversion())));
            }
            return comparison();
        }

        Expected<int32_t> comparison()
        {
            AstChildren ch;
            ch.push_back(CL_TRY(bitwise_or()));
            uint32_t source_pos = source_pos_for_token();
            while(1)
            {
                bool valid_lookahead = false;
                switch(peek())
                {
                    case Token::EQEQUAL:
                    case Token::NOTEQUAL:
                    case Token::LESS:
                    case Token::LESSEQUAL:
                    case Token::GREATEREQUAL:
                    case Token::GREATER:
                    case Token::IN:
                    case Token::IS:
                    case Token::NOT:
                        valid_lookahead = true;
                        break;
                    default:
                        break;
                }
                if(!valid_lookahead)
                    break;
                ch.push_back(CL_TRY(comparison_fragment()));
            }

            if(ch.size() == 1)
            {
                return Expected<int32_t>::ok(ch[0]);
            }
            else
            {
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstNodeKind::EXPRESSION_COMPARISON, source_pos, ch));
            }
        }

        Expected<int32_t> comparison_fragment()
        {
            AstOperatorKind ok = AstOperatorKind::NOP;
            uint32_t source_pos = source_pos_for_token();
            if(match(Token::EQEQUAL))
            {
                ok = AstOperatorKind::EQUAL;
            }
            else if(match(Token::NOTEQUAL))
            {
                ok = AstOperatorKind::NOT_EQUAL;
            }
            else if(match(Token::LESS))
            {
                ok = AstOperatorKind::LESS;
            }
            else if(match(Token::LESSEQUAL))
            {
                ok = AstOperatorKind::LESS_EQUAL;
            }
            else if(match(Token::GREATEREQUAL))
            {
                ok = AstOperatorKind::GREATER_EQUAL;
            }
            else if(match(Token::GREATER))
            {
                ok = AstOperatorKind::GREATER;
            }
            else if(match(Token::IS))
            {
                ok = AstOperatorKind::IS;
                if(match(Token::NOT))
                {
                    ok = AstOperatorKind::IS_NOT;
                }
            }
            else if(match(Token::IN))
            {
                ok = AstOperatorKind::IN;
            }
            else if(match(Token::NOT))
            {
                CL_TRY(consume(Token::IN));
                ok = AstOperatorKind::NOT_IN;
            }
            assert(ok != AstOperatorKind::NOP);
            int32_t ch = CL_TRY(bitwise_or());
            return Expected<int32_t>::ok(ast.emplace_back(
                AstKind(AstNodeKind::EXPRESSION_COMPARISON_FRAGMENT, ok),
                source_pos, ch));
        }

        Expected<int32_t> bitwise_or()
        {
            int32_t result = CL_TRY(bitwise_xor());
            while(match(Token::VBAR))
            {
                uint32_t source_pos = source_pos_for_previous_token();
                int32_t rhs = CL_TRY(bitwise_xor());
                result =
                    ast.emplace_back(AstKind(AstNodeKind::EXPRESSION_BINARY,
                                             AstOperatorKind::BITWISE_OR),
                                     source_pos, result, rhs);
            }
            return Expected<int32_t>::ok(result);
        }

        Expected<int32_t> bitwise_xor()
        {
            int32_t result = CL_TRY(bitwise_and());
            while(match(Token::CIRCUMFLEX))
            {
                uint32_t source_pos = source_pos_for_previous_token();
                int32_t rhs = CL_TRY(bitwise_and());
                result =
                    ast.emplace_back(AstKind(AstNodeKind::EXPRESSION_BINARY,
                                             AstOperatorKind::BITWISE_XOR),
                                     source_pos, result, rhs);
            }
            return Expected<int32_t>::ok(result);
        }

        Expected<int32_t> bitwise_and()
        {
            int32_t result = CL_TRY(shift_expr());
            while(match(Token::AMPER))
            {
                uint32_t source_pos = source_pos_for_previous_token();
                int32_t rhs = CL_TRY(shift_expr());
                result =
                    ast.emplace_back(AstKind(AstNodeKind::EXPRESSION_BINARY,
                                             AstOperatorKind::BITWISE_AND),
                                     source_pos, result, rhs);
            }
            return Expected<int32_t>::ok(result);
        }

        Expected<int32_t> shift_expr()
        {
            int32_t result = CL_TRY(sum());
            while(true)
            {
                AstOperatorKind op_kind = AstOperatorKind::NOP;
                switch(peek())
                {
                    case Token::LEFTSHIFT:
                        op_kind = AstOperatorKind::LEFTSHIFT;
                        break;
                    case Token::RIGHTSHIFT:
                        op_kind = AstOperatorKind::RIGHTSHIFT;
                        break;

                    default:
                        return Expected<int32_t>::ok(result);
                }

                uint32_t source_pos = source_pos_and_advance();
                int32_t rhs = CL_TRY(sum());
                result = ast.emplace_back(
                    AstKind(AstNodeKind::EXPRESSION_BINARY, op_kind),
                    source_pos, result, rhs);
            }
        }

        Expected<int32_t> sum()
        {
            int32_t result = CL_TRY(term());
            while(true)
            {
                AstOperatorKind op_kind = AstOperatorKind::NOP;
                switch(peek())
                {
                    case Token::PLUS:
                        op_kind = AstOperatorKind::ADD;
                        break;
                    case Token::MINUS:
                        op_kind = AstOperatorKind::SUBTRACT;
                        break;

                    default:
                        return Expected<int32_t>::ok(result);
                }

                uint32_t source_pos = source_pos_and_advance();
                int32_t rhs = CL_TRY(term());
                result = ast.emplace_back(
                    AstKind(AstNodeKind::EXPRESSION_BINARY, op_kind),
                    source_pos, result, rhs);
            }
        }

        Expected<int32_t> term()
        {
            int32_t result = CL_TRY(factor());
            while(true)
            {
                AstOperatorKind op_kind = AstOperatorKind::NOP;
                switch(peek())
                {
                    case Token::STAR:
                        op_kind = AstOperatorKind::MULTIPLY;
                        break;
                    case Token::SLASH:
                        op_kind = AstOperatorKind::DIVIDE;
                        break;
                    case Token::DOUBLESLASH:
                        op_kind = AstOperatorKind::INT_DIVIDE;
                        break;
                    case Token::PERCENT:
                        op_kind = AstOperatorKind::MODULO;
                        break;
                    case Token::AT:
                        op_kind = AstOperatorKind::MATMULT;
                        break;

                    default:
                        return Expected<int32_t>::ok(result);
                }

                uint32_t source_pos = source_pos_and_advance();
                int32_t rhs = CL_TRY(factor());
                result = ast.emplace_back(
                    AstKind(AstNodeKind::EXPRESSION_BINARY, op_kind),
                    source_pos, result, rhs);
            }
        }

        Expected<int32_t> factor()
        {
            AstOperatorKind op_kind = AstOperatorKind::NOP;
            switch(peek())
            {
                case Token::PLUS:
                    op_kind = AstOperatorKind::PLUS;
                    break;
                case Token::MINUS:
                    op_kind = AstOperatorKind::NEGATE;
                    break;
                case Token::TILDE:
                    op_kind = AstOperatorKind::BITWISE_NOT;
                    break;

                default:
                    return power();
            }

            uint32_t source_pos = source_pos_and_advance();
            int32_t inner = CL_TRY(factor());
            return Expected<int32_t>::ok(ast.emplace_back(
                AstKind(AstNodeKind::EXPRESSION_UNARY, op_kind), source_pos,
                inner));
        }

        Expected<int32_t> power()
        {
            int32_t lhs = CL_TRY(await_primary());
            if(peek() == Token::DOUBLESTAR)
            {
                uint32_t source_pos = source_pos_and_advance();
                int32_t rhs = CL_TRY(factor());
                return Expected<int32_t>::ok(
                    ast.emplace_back(AstKind(AstNodeKind::EXPRESSION_BINARY,
                                             AstOperatorKind::POWER),
                                     source_pos, lhs, rhs));
            }
            else
            {
                return Expected<int32_t>::ok(lhs);
            }
        }

        Expected<int32_t> await_primary()
        {
            int32_t result = CL_TRY(primary());
            while(true)
            {
                switch(peek())
                {
                    case Token::DOT:
                        {
                            uint32_t source_pos = source_pos_and_advance();
                            CL_TRY(consume(Token::NAME));
                            std::wstring name =
                                std::wstring(string_for_name_token(
                                    *ast.compilation_unit,
                                    source_pos_for_previous_token()));
                            TValue<String> name_value =
                                vm.get_or_create_interned_string_value(name);
                            result = ast.emplace_back(
                                AstNodeKind::EXPRESSION_ATTRIBUTE, source_pos,
                                AstChildren{result}, name_value);
                            break;
                        }
                    case Token::LPAR:  // function call
                        {
                            uint32_t source_pos =
                                source_pos_and_advance();  // skip over the LPAR
                            int32_t args = CL_TRY(arguments());
                            CL_TRY(consume(Token::RPAR));
                            result =
                                ast.emplace_back(AstNodeKind::EXPRESSION_CALL,
                                                 source_pos, result, args);
                            break;
                        }
                    case Token::LSQB:
                        {
                            uint32_t source_pos = source_pos_and_advance();
                            int32_t index = CL_TRY(subscript_key(source_pos));
                            CL_TRY(consume(Token::RSQB));
                            result = ast.emplace_back(
                                AstKind(AstNodeKind::EXPRESSION_BINARY,
                                        AstOperatorKind::SUBSCRIPT),
                                source_pos, result, index);
                            break;
                        }

                    default:
                        return Expected<int32_t>::ok(result);
                }
            }
        }

        Expected<int32_t> subscript_key(uint32_t source_pos)
        {
            int32_t lower = -1;
            int32_t upper = -1;
            int32_t step = -1;

            if(peek() != Token::COLON)
            {
                bool bare_assignment =
                    peek() == Token::NAME && peek2() == Token::COLONEQUAL;
                lower = CL_TRY(named_expression());
                if(bare_assignment && peek() == Token::COLON)
                {
                    return Expected<int32_t>::raise_exception(
                        thread, L"SyntaxError",
                        L"assignment expression in slice must "
                        L"be parenthesized");
                }
                if(peek() != Token::COLON)
                {
                    if(peek() == Token::COMMA)
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"multidimensional subscripts are not "
                            L"implemented yet");
                    }
                    return Expected<int32_t>::ok(lower);
                }
            }

            CL_TRY(consume(Token::COLON));
            if(peek() != Token::COLON && peek() != Token::RSQB &&
               peek() != Token::COMMA)
            {
                upper = CL_TRY(expression());
            }
            if(match(Token::COLON))
            {
                if(peek() != Token::RSQB && peek() != Token::COMMA)
                {
                    step = CL_TRY(expression());
                }
            }
            if(peek() == Token::COMMA)
            {
                return Expected<int32_t>::raise_exception(
                    thread, L"SyntaxError",
                    L"multidimensional subscripts are not implemented yet");
            }

            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::EXPRESSION_SLICE, source_pos,
                                 AstChildren{lower, upper, step}));
        }

        Expected<int32_t> arguments() { return args(); }

        Expected<int32_t> args()
        {
            int32_t source_pos = source_pos_for_token();
            AstChildren ch;
            std::unordered_set<std::wstring> keyword_names;
            bool seen_keyword = false;
            bool seen_mapping_unpack = false;
            while(peek() != Token::RPAR)
            {
                if(peek() == Token::STAR)
                {
                    if(seen_mapping_unpack)
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"iterable argument unpacking follows keyword "
                            L"argument unpacking");
                    }
                    uint32_t star_pos = source_pos_and_advance();
                    int32_t value = CL_TRY(bitwise_or());
                    ch.push_back(
                        ast.emplace_back(AstNodeKind::CALL_ARGUMENT_STARRED,
                                         star_pos, AstChildren{value}));
                }
                else if(peek() == Token::DOUBLESTAR)
                {
                    uint32_t star_pos = source_pos_and_advance();
                    int32_t value = CL_TRY(expression());
                    ch.push_back(
                        ast.emplace_back(AstNodeKind::CALL_ARGUMENT_KEYWORD,
                                         star_pos, AstChildren{value}));
                    seen_keyword = true;
                    seen_mapping_unpack = true;
                }
                else if(peek() == Token::NAME && peek2() == Token::EQUAL)
                {
                    uint32_t name_source_pos = source_pos_and_advance();
                    std::wstring name = std::wstring(string_for_name_token(
                        *ast.compilation_unit, name_source_pos));
                    if(!keyword_names.insert(name).second)
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"keyword argument repeated");
                    }
                    TValue<String> name_value =
                        vm.get_or_create_interned_string_value(name);
                    CL_TRY(consume(Token::EQUAL));
                    int32_t value = CL_TRY(expression());
                    ch.push_back(ast.emplace_back(
                        AstNodeKind::CALL_ARGUMENT_KEYWORD, name_source_pos,
                        AstChildren{value}, name_value));
                    seen_keyword = true;
                }
                else
                {
                    if(seen_keyword)
                    {
                        if(peek() == Token::NAME && is_tokenizer_error(peek2()))
                        {
                            advance();
                        }
                        CL_TRY(propagate_tokenizer_error());
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"positional argument follows keyword argument");
                    }
                    int32_t value = CL_TRY(named_expression());
                    ch.push_back(ast.emplace_back(
                        AstNodeKind::CALL_ARGUMENT_POSITIONAL,
                        ast.source_offsets[value], AstChildren{value}));
                }
                if(!match(Token::COMMA))
                    break;
                if(peek() == Token::RPAR)
                    break;
            }
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::PARAMETER_SEQUENCE, source_pos, ch));
        }

        Expected<int32_t> primary() { return atom(); }

        [[nodiscard]] Expected<int32_t> string_literals()
        {
            uint32_t source_pos = source_pos_for_token();
            std::wstring text;
            std::vector<uint8_t> bytes;
            bool has_text = false;
            bool has_bytes = false;
            do
            {
                std::wstring_view token = string_for_string_token(
                    *ast.compilation_unit, source_pos_for_token());
                LiteralPrefix prefix = parse_literal_prefix(token);
                std::wstring normalized_body;
                std::wstring_view body = CL_TRY(string_literal_body(
                    thread, token, prefix.length, normalized_body));
                if(prefix.is_bytes)
                {
                    has_bytes = true;
                    CL_TRY(append_python_bytes_literal(thread, body, prefix,
                                                       bytes));
                }
                else
                {
                    has_text = true;
                    CL_TRY(append_python_string_literal(thread, body, prefix,
                                                        text));
                }
                advance();
            }
            while(peek() == Token::STRING);

            // Report malformed literal tokens before rejecting mixed kinds.
            if(has_bytes && has_text)
            {
                CL_TRY(propagate_tokenizer_error());
                return Expected<int32_t>::raise_exception(
                    thread, L"SyntaxError",
                    L"cannot mix bytes and nonbytes literals");
            }
            if(has_bytes)
            {
                TValue<Bytes> value =
                    make_object_value<Bytes>(std::span<const uint8_t>(bytes));
                return Expected<int32_t>::ok(
                    ast.emplace_back(AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                             AstOperatorKind::BYTES),
                                     source_pos, value));
            }
            TValue<String> value = vm.get_or_create_interned_string_value(text);
            return Expected<int32_t>::ok(
                ast.emplace_back(AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                         AstOperatorKind::STRING),
                                 source_pos, value));
        }

        Expected<int32_t> atom()
        {
            switch(peek())
            {
                case Token::NAME:
                    {
                        std::wstring name = std::wstring(string_for_name_token(
                            *ast.compilation_unit, source_pos_for_token()));
                        TValue<String> v =
                            vm.get_or_create_interned_string_value(name);
                        return Expected<int32_t>::ok(ast.emplace_back(
                            AstNodeKind::EXPRESSION_VARIABLE_REFERENCE,
                            source_pos_and_advance(), v));
                    }

                case Token::INT_NUMBER:
                    {
                        std::wstring_view token = string_for_int_number_token(
                            *ast.compilation_unit, source_pos_for_token());
                        bool has_radix_prefix =
                            token.size() >= 2 && token.front() == L'0' &&
                            std::wstring_view(L"xXoObB").find(token[1]) !=
                                std::wstring_view::npos;
                        ThreadState *default_thread = vm.get_default_thread();
                        Value v = CL_TRY(
                            has_radix_prefix
                                ? parse_int_string_view(default_thread, token,
                                                        0)
                                : parse_int_string_view(default_thread, token));
                        return Expected<int32_t>::ok(ast.emplace_back(
                            AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                    AstOperatorKind::NUMBER),
                            source_pos_and_advance(), v));
                    }
                case Token::FLOAT_NUMBER:
                    {
                        std::wstring_view token = string_for_float_number_token(
                            *ast.compilation_unit, source_pos_for_token());
                        double value = parse_float_literal(token);
                        TValue<Float> v = make_object_value<Float>(value);
                        return Expected<int32_t>::ok(ast.emplace_back(
                            AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                    AstOperatorKind::NUMBER),
                            source_pos_and_advance(), v));
                    }
                case Token::STRING:
                    return string_literals();
                case Token::NONE:
                    return Expected<int32_t>::ok(ast.emplace_back(
                        AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                AstOperatorKind::NONE),
                        source_pos_and_advance(), Value::None()));
                case Token::TRUE:
                    return Expected<int32_t>::ok(ast.emplace_back(
                        AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                AstOperatorKind::TRUE),
                        source_pos_and_advance(), Value::True()));
                case Token::FALSE:
                    return Expected<int32_t>::ok(ast.emplace_back(
                        AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                AstOperatorKind::FALSE),
                        source_pos_and_advance(), Value::False()));
                case Token::ELLIPSIS:
                    return Expected<int32_t>::ok(ast.emplace_back(
                        AstKind(AstNodeKind::EXPRESSION_LITERAL,
                                AstOperatorKind::ELLIPSIS),
                        source_pos_and_advance(), Value::Ellipsis()));
                case Token::LPAR:
                    {
                        uint32_t tuple_start_pos = source_pos_and_advance();
                        if(match(Token::RPAR))
                        {
                            return Expected<int32_t>::ok(ast.emplace_back(
                                AstNodeKind::EXPRESSION_TUPLE, tuple_start_pos,
                                AstChildren{}));
                        }

                        int32_t result = CL_TRY(named_expression());
                        if(peek() == Token::COMMA)
                        {
                            AstChildren children =
                                CL_TRY(sequence_until_stop_token(
                                    result, &Parser::named_expression,
                                    Token::COMMA, Token::RPAR));
                            CL_TRY(consume(Token::RPAR));
                            return Expected<int32_t>::ok(
                                ast.emplace_back(AstNodeKind::EXPRESSION_TUPLE,
                                                 tuple_start_pos, children));
                        }

                        CL_TRY(consume(Token::RPAR));
                        return Expected<int32_t>::ok(result);
                    }
                case Token::LSQB:
                    {
                        uint32_t list_start_pos = source_pos_and_advance();
                        AstChildren children;
                        if(peek() != Token::RSQB)
                        {
                            children.push_back(CL_TRY(named_expression()));
                            while(match(Token::COMMA))
                            {
                                if(peek() == Token::RSQB)
                                {
                                    break;
                                }
                                children.push_back(CL_TRY(named_expression()));
                            }
                        }
                        CL_TRY(consume(Token::RSQB));
                        return Expected<int32_t>::ok(
                            ast.emplace_back(AstNodeKind::EXPRESSION_LIST,
                                             list_start_pos, children));
                    }
                case Token::LBRACE:
                    {
                        uint32_t dict_start_pos = source_pos_and_advance();
                        AstChildren children;
                        if(peek() != Token::RBRACE)
                        {
                            children.push_back(CL_TRY(expression()));
                            CL_TRY(consume(Token::COLON));
                            children.push_back(CL_TRY(expression()));
                            while(match(Token::COMMA))
                            {
                                if(peek() == Token::RBRACE)
                                {
                                    break;
                                }
                                children.push_back(CL_TRY(expression()));
                                CL_TRY(consume(Token::COLON));
                                children.push_back(CL_TRY(expression()));
                            }
                        }
                        CL_TRY(consume(Token::RBRACE));
                        return Expected<int32_t>::ok(
                            ast.emplace_back(AstNodeKind::EXPRESSION_DICT,
                                             dict_start_pos, children));
                    }

                default:
                    uint32_t source_pos = source_pos_for_token();
                    if(is_tokenizer_error(peek()))
                    {
                        return raise_parse_error_for_tokenizer_error<int32_t>(
                            peek(), source_pos, indentation_level);
                    }
                    return raise_parse_error<int32_t>(
                        {unexpected_token_message(peek(), source_pos)});

                    // TODO NAME, STRING, parenthesis, tuples, lists, dicts, ...
                    // (ELLIPSIS)
            }
        }

        uint32_t assignment_target_source_pos(int32_t node_idx)
        {
            AstKind kind = ast.kinds[node_idx];
            switch(kind.node_kind)
            {
                case AstNodeKind::EXPRESSION_BINARY:
                case AstNodeKind::EXPRESSION_UNARY:
                case AstNodeKind::EXPRESSION_COMPARISON:
                case AstNodeKind::EXPRESSION_SHORTCUTTING_BINARY:
                case AstNodeKind::EXPRESSION_CALL:
                case AstNodeKind::EXPRESSION_ASSIGN:
                    return assignment_target_source_pos(
                        ast.children[node_idx][0]);

                default:
                    return ast.source_offsets[node_idx];
            }
        }

        Expected<void> validate_assignment_target(int32_t lhs)
        {
            if(ast.kinds[lhs].node_kind ==
                   AstNodeKind::EXPRESSION_VARIABLE_REFERENCE ||
               ast.kinds[lhs].node_kind == AstNodeKind::EXPRESSION_ATTRIBUTE ||
               (ast.kinds[lhs].node_kind == AstNodeKind::EXPRESSION_BINARY &&
                ast.kinds[lhs].operator_kind == AstOperatorKind::SUBSCRIPT))
            {
                return Expected<void>::ok();
            }

            std::wstring message =
                L"assignment target must be a simple variable, attribute, or "
                L"subscript";
            message += format_error_context(assignment_target_source_pos(lhs));
            return Expected<void>::raise_exception(thread, L"SyntaxError",
                                                   message.c_str());
        }

        uint32_t del_target_source_pos(int32_t node_idx)
        {
            return assignment_target_source_pos(node_idx);
        }

        Expected<void> validate_del_target(int32_t target)
        {
            if(ast.kinds[target].node_kind ==
                   AstNodeKind::EXPRESSION_VARIABLE_REFERENCE ||
               ast.kinds[target].node_kind ==
                   AstNodeKind::EXPRESSION_ATTRIBUTE ||
               (ast.kinds[target].node_kind == AstNodeKind::EXPRESSION_BINARY &&
                ast.kinds[target].operator_kind == AstOperatorKind::SUBSCRIPT))
            {
                return Expected<void>::ok();
            }

            std::wstring message =
                L"del target must be a variable, attribute, or subscript";
            message += format_error_context(del_target_source_pos(target));
            return Expected<void>::raise_exception(thread, L"SyntaxError",
                                                   message.c_str());
        }

        Expected<int32_t> assignment()
        {
            int32_t source_pos = source_pos_for_token();
            bool lhs_parenthesized = peek() == Token::LPAR;
            int32_t lhs = CL_TRY(star_expressions());

            if(match(Token::COLON))
            {
                CL_TRY(validate_assignment_target(lhs));
                int32_t annotation = CL_TRY(expression());
                AstChildren annotation_children{lhs, annotation};
                if(match(Token::EQUAL))
                {
                    annotation_children.push_back(CL_TRY(annotated_rhs()));
                }
                AstNodeKind kind =
                    !lhs_parenthesized &&
                            ast.kinds[lhs].node_kind ==
                                AstNodeKind::EXPRESSION_VARIABLE_REFERENCE
                        ? AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE
                        : AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE;
                return Expected<int32_t>::ok(
                    ast.emplace_back(kind, source_pos, annotation_children));
            }

            AstOperatorKind op_kind = AstOperatorKind::FALSE;
            switch(peek())
            {
                case Token::EQUAL:
                    op_kind = AstOperatorKind::NOP;
                    break;
                case Token::PLUSEQUAL:
                    op_kind = AstOperatorKind::ADD;
                    break;
                case Token::MINEQUAL:
                    op_kind = AstOperatorKind::SUBTRACT;
                    break;
                case Token::STAREQUAL:
                    op_kind = AstOperatorKind::MULTIPLY;
                    break;
                case Token::ATEQUAL:
                    op_kind = AstOperatorKind::MATMULT;
                    break;
                case Token::SLASHEQUAL:
                    op_kind = AstOperatorKind::DIVIDE;
                    break;
                case Token::PERCENTEQUAL:
                    op_kind = AstOperatorKind::MODULO;
                    break;
                case Token::AMPEREQUAL:
                    op_kind = AstOperatorKind::BITWISE_AND;
                    break;
                case Token::VBAREQUAL:
                    op_kind = AstOperatorKind::BITWISE_OR;
                    break;
                case Token::CIRCUMFLEXEQUAL:
                    op_kind = AstOperatorKind::BITWISE_XOR;
                    break;
                case Token::LEFTSHIFTEQUAL:
                    op_kind = AstOperatorKind::LEFTSHIFT;
                    break;
                case Token::RIGHTSHIFTEQUAL:
                    op_kind = AstOperatorKind::RIGHTSHIFT;
                    break;
                case Token::DOUBLESTAREQUAL:
                    op_kind = AstOperatorKind::POWER;
                    break;
                case Token::DOUBLESLASHEQUAL:
                    op_kind = AstOperatorKind::INT_DIVIDE;
                    break;
                default:
                    return Expected<int32_t>::ok(ast.emplace_back(
                        AstNodeKind::STATEMENT_EXPRESSION, source_pos, lhs));
            }

            CL_TRY(validate_assignment_target(lhs));
            source_pos = source_pos_and_advance();
            int32_t rhs = CL_TRY(annotated_rhs());
            return Expected<int32_t>::ok(ast.emplace_back(
                AstKind(AstNodeKind::STATEMENT_ASSIGN, op_kind), source_pos,
                lhs, rhs));
        }

        Expected<int32_t> yield_expr()
        {
            return not_implemented(L"yield expression");
        }

        Expected<int32_t> annotated_rhs()
        {
            switch(peek())
            {
                case Token::YIELD:
                    return yield_expr();
                default:
                    return star_expressions();
            }
        }

        Expected<int32_t> return_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::RETURN));
            AstChildren ch;
            if(peek() != Token::NEWLINE && peek() != Token::SEMI)
            {
                ch.push_back(CL_TRY(star_expressions()));
            }
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_RETURN, source_pos, ch));
        }

        Expected<int32_t> raise_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::RAISE));
            if(peek() == Token::NEWLINE || peek() == Token::SEMI ||
               peek() == Token::DEDENT || peek() == Token::ENDMARKER)
            {
                AstChildren ch;
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstNodeKind::STATEMENT_RAISE, source_pos, ch));
            }

            AstChildren ch;
            ch.push_back(CL_TRY(expression()));
            if(peek() == Token::FROM)
            {
                return not_implemented(L"raise from statement");
            }
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::STATEMENT_RAISE, source_pos, ch));
        }

        Expected<int32_t> import_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            if(match(Token::FROM))
            {
                int64_t level = 0;
                while(peek() == Token::DOT || peek() == Token::ELLIPSIS)
                {
                    level += advance() == Token::ELLIPSIS ? 3 : 1;
                }

                std::wstring module_name;
                uint32_t module_source_pos = source_pos;
                if(peek() != Token::IMPORT)
                {
                    CL_TRY(consume(Token::NAME));
                    module_source_pos = source_pos_for_previous_token();
                    module_name = std::wstring(string_for_name_token(
                        *ast.compilation_unit, module_source_pos));
                    while(match(Token::DOT))
                    {
                        CL_TRY(consume(Token::NAME));
                        uint32_t component_source_pos =
                            source_pos_for_previous_token();
                        module_name += L".";
                        module_name += std::wstring(string_for_name_token(
                            *ast.compilation_unit, component_source_pos));
                    }
                }
                else if(level == 0)
                {
                    CL_TRY(consume(Token::NAME));
                }
                CL_TRY(consume(Token::IMPORT));
                if(peek() == Token::STAR)
                {
                    CL_TRY(consume(Token::STAR));
                    AstChildren targets;
                    targets.push_back(ast.emplace_back(
                        AstNodeKind::EXPRESSION_LITERAL, module_source_pos,
                        Value::from_smi(level)));
                    targets.push_back(ast.emplace_back(
                        AstNodeKind::IMPORT_STAR,
                        source_pos_for_previous_token(), AstChildren{}));
                    return Expected<int32_t>::ok(ast.emplace_back(
                        AstNodeKind::STATEMENT_IMPORT_FROM, source_pos, targets,
                        vm.get_or_create_interned_string_value(module_name)));
                }

                bool parenthesized = match(Token::LPAR);
                AstChildren targets;
                targets.push_back(ast.emplace_back(
                    AstNodeKind::EXPRESSION_LITERAL, module_source_pos,
                    Value::from_smi(level)));
                while(true)
                {
                    CL_TRY(consume(Token::NAME));
                    uint32_t name_source_pos = source_pos_for_previous_token();
                    std::wstring name = std::wstring(string_for_name_token(
                        *ast.compilation_unit, name_source_pos));
                    std::wstring store_name = name;
                    if(match(Token::AS))
                    {
                        CL_TRY(consume(Token::NAME));
                        store_name = std::wstring(string_for_name_token(
                            *ast.compilation_unit,
                            source_pos_for_previous_token()));
                    }
                    TValue<String> store_name_value =
                        vm.get_or_create_interned_string_value(store_name);
                    int32_t target = ast.emplace_back(
                        AstNodeKind::EXPRESSION_VARIABLE_REFERENCE,
                        name_source_pos, store_name_value);
                    TValue<String> name_value =
                        vm.get_or_create_interned_string_value(name);
                    AstChildren alias_children{target};
                    if(store_name != name)
                    {
                        alias_children.push_back(
                            ast.emplace_back(AstNodeKind::EXPRESSION_LITERAL,
                                             name_source_pos, Value::True()));
                    }
                    targets.push_back(ast.emplace_back(
                        AstNodeKind::IMPORT_ALIAS, name_source_pos,
                        alias_children, name_value));
                    if(!match(Token::COMMA))
                    {
                        break;
                    }
                    while(parenthesized && match(Token::NEWLINE))
                    {
                    }
                    if(parenthesized && peek() == Token::RPAR)
                    {
                        break;
                    }
                    if(!parenthesized &&
                       (peek() == Token::NEWLINE || peek() == Token::SEMI))
                    {
                        break;
                    }
                }
                if(parenthesized)
                {
                    while(match(Token::NEWLINE))
                    {
                    }
                    CL_TRY(consume(Token::RPAR));
                }

                TValue<String> module_name_value =
                    vm.get_or_create_interned_string_value(module_name);
                return Expected<int32_t>::ok(
                    ast.emplace_back(AstNodeKind::STATEMENT_IMPORT_FROM,
                                     source_pos, targets, module_name_value));
            }

            CL_TRY(consume(Token::IMPORT));
            AstChildren aliases;
            while(true)
            {
                CL_TRY(consume(Token::NAME));
                uint32_t name_source_pos = source_pos_for_previous_token();
                std::wstring name = std::wstring(string_for_name_token(
                    *ast.compilation_unit, name_source_pos));
                std::wstring store_name = name;
                bool has_alias = false;
                while(match(Token::DOT))
                {
                    CL_TRY(consume(Token::NAME));
                    uint32_t component_source_pos =
                        source_pos_for_previous_token();
                    name += L".";
                    name += std::wstring(string_for_name_token(
                        *ast.compilation_unit, component_source_pos));
                }

                if(match(Token::AS))
                {
                    has_alias = true;
                    CL_TRY(consume(Token::NAME));
                    store_name = std::wstring(
                        string_for_name_token(*ast.compilation_unit,
                                              source_pos_for_previous_token()));
                }

                TValue<String> store_name_value =
                    vm.get_or_create_interned_string_value(store_name);
                int32_t target =
                    ast.emplace_back(AstNodeKind::EXPRESSION_VARIABLE_REFERENCE,
                                     name_source_pos, store_name_value);
                TValue<String> full_name_value =
                    vm.get_or_create_interned_string_value(name);
                AstChildren alias_children{target};
                if(has_alias)
                {
                    alias_children.push_back(
                        ast.emplace_back(AstNodeKind::EXPRESSION_LITERAL,
                                         name_source_pos, Value::True()));
                }
                aliases.push_back(
                    ast.emplace_back(AstNodeKind::IMPORT_ALIAS, name_source_pos,
                                     alias_children, full_name_value));

                if(!match(Token::COMMA))
                {
                    break;
                }
                if(peek() == Token::NEWLINE || peek() == Token::SEMI)
                {
                    break;
                }
            }

            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_IMPORT, source_pos, aliases));
        }

        Expected<int32_t> del_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::DEL));
            AstChildren ch;
            ch.push_back(CL_TRY(star_expressions()));
            CL_TRY(propagate_tokenizer_error());
            CL_TRY(validate_del_target(ch.back()));
            while(match(Token::COMMA))
            {
                if(peek() == Token::NEWLINE || peek() == Token::SEMI)
                {
                    break;
                }
                ch.push_back(CL_TRY(star_expressions()));
                CL_TRY(propagate_tokenizer_error());
                CL_TRY(validate_del_target(ch.back()));
            }
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::STATEMENT_DEL, source_pos, ch));
        }

        Expected<int32_t> yield_stmt()
        {
            return not_implemented(L"yield statement");
        }

        Expected<int32_t> assert_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::ASSERT));
            AstChildren ch;
            ch.push_back(CL_TRY(expression()));
            if(match(Token::COMMA))
            {
                ch.push_back(CL_TRY(expression()));
            }
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_ASSERT, source_pos, ch));
        }

        Expected<int32_t> break_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::BREAK));
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::STATEMENT_BREAK, source_pos, {}));
        }

        Expected<int32_t> continue_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::CONTINUE));
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_CONTINUE, source_pos, {}));
        }

        Expected<int32_t> pass_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::PASS));
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_PASS, source_pos, AstChildren{}));
        }

        Expected<int32_t> scope_declaration(Token keyword, AstNodeKind kind)
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(keyword));

            AstChildren ch;
            do
            {
                CL_TRY(consume(Token::NAME));
                uint32_t name_source_pos = source_pos_for_previous_token();
                std::wstring name = std::wstring(string_for_name_token(
                    *ast.compilation_unit, name_source_pos));
                TValue<String> v = vm.get_or_create_interned_string_value(name);
                ch.push_back(
                    ast.emplace_back(AstNodeKind::EXPRESSION_VARIABLE_REFERENCE,
                                     name_source_pos, v));
            }
            while(match(Token::COMMA));

            return Expected<int32_t>::ok(
                ast.emplace_back(kind, source_pos, ch));
        }

        Expected<int32_t> simple_stmt()
        {
            switch(peek())
            {
                case Token::RETURN:
                    return return_stmt();
                case Token::RAISE:
                    return raise_stmt();
                case Token::IMPORT:
                case Token::FROM:
                    return import_stmt();

                case Token::DEL:
                    return del_stmt();
                case Token::YIELD:
                    return yield_stmt();
                case Token::ASSERT:
                    return assert_stmt();
                case Token::BREAK:
                    return break_stmt();
                case Token::CONTINUE:
                    return continue_stmt();
                case Token::PASS:
                    return pass_stmt();
                case Token::GLOBAL:
                    return scope_declaration(Token::GLOBAL,
                                             AstNodeKind::STATEMENT_GLOBAL);
                case Token::NONLOCAL:
                    return scope_declaration(Token::NONLOCAL,
                                             AstNodeKind::STATEMENT_NONLOCAL);

                default:
                    return assignment();
            }
        }

        Expected<int32_t> simple_stmts()
        {
            AstChildren children;
            int32_t source_pos = source_pos_for_token();
            do
            {

                children.emplace_back(CL_TRY(simple_stmt()));
            }
            while(match(Token::SEMI));

            CL_TRY(consume(Token::NEWLINE));

            if(children.size() == 1)
            {
                return Expected<int32_t>::ok(children[0]);
            }
            else
            {
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstNodeKind::STATEMENT_SEQUENCE, source_pos, children));
            }
        }

        Expected<int32_t> decorated_definition()
        {
            uint32_t source_pos = source_pos_for_token();
            AstChildren decorators;
            do
            {
                CL_TRY(consume(Token::AT));
                decorators.push_back(CL_TRY(named_expression()));
                CL_TRY(consume(Token::NEWLINE));
            }
            while(peek() == Token::AT);

            Token next = peek();
            if(next == Token::DEF || next == Token::CLASS)
            {
                int32_t decorator_sequence = ast.emplace_back(
                    AstNodeKind::DECORATOR_SEQUENCE, source_pos, decorators);
                if(next == Token::DEF)
                    return function_def(decorator_sequence);
                return class_def(decorator_sequence);
            }
            uint32_t next_source_pos = source_pos_for_token();
            if(is_tokenizer_error(next))
            {
                return raise_parse_error_for_tokenizer_error<int32_t>(
                    next, next_source_pos, indentation_level);
            }
            // The tokenizer emits any implicit closing dedents at EOF.
            bool incomplete =
                start_rule == StartRule::Interactive &&
                (next == Token::ENDMARKER ||
                 (next == Token::DEDENT &&
                  next_source_pos == token_vec.source_offsets.back()));
            return raise_parse_error<int32_t>(
                {L"expected 'def' or 'class' after decorator" +
                     format_error_context(next_source_pos),
                 incomplete, incomplete ? indentation_level : 0});
        }

        Expected<int32_t> function_def(int32_t decorators = -1)
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::DEF));  // todo worry about async later
            CL_TRY(consume(Token::NAME));
            std::wstring name = std::wstring(string_for_name_token(
                *ast.compilation_unit, source_pos_for_previous_token()));
            TValue<String> name_str =
                vm.get_or_create_interned_string_value(name);
            CL_TRY(consume(Token::LPAR));
            int32_t param_seq = CL_TRY(parameters(ParameterSyntax::Def));
            CL_TRY(consume(Token::RPAR));
            if(peek() == Token::RARROW)
            {
                CL_TRY(consume(Token::RARROW));
                CL_TRY(expression());  // just swallow that return type
                                       // definition, we ignore it
            }

            CL_TRY(consume(Token::COLON));
            // todo worry about func_type_comment later
            int32_t body = CL_TRY(block());
            AstChildren children{param_seq, body};
            if(decorators >= 0)
                children.push_back(decorators);
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::STATEMENT_FUNCTION_DEF,
                                 source_pos, children, name_str));
        }

        Expected<int32_t> lambda_expression()
        {
            uint32_t source_pos = source_pos_and_advance();
            int32_t signature = CL_TRY(parameters(ParameterSyntax::Lambda));
            CL_TRY(consume(Token::COLON));
            int32_t body = CL_TRY(expression());
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::EXPRESSION_LAMBDA, source_pos, signature, body));
        }

        enum class ParameterSyntax
        {
            Def,
            Lambda,
        };

        int32_t parameter_sequence(uint32_t source_pos, AstChildren children)
        {
            return ast.emplace_back(AstNodeKind::PARAMETER_SEQUENCE, source_pos,
                                    children);
        }

        Expected<int32_t> parse_named_parameter(AstNodeKind kind,
                                                ParameterSyntax syntax)
        {
            CL_TRY(consume(Token::NAME));
            uint32_t name_source_pos = source_pos_for_previous_token();
            std::wstring_view name =
                string_for_name_token(*ast.compilation_unit, name_source_pos);
            TValue<String> v = vm.get_or_create_interned_string_value(name);
            AstChildren parameter_children;
            if(syntax == ParameterSyntax::Def && match(Token::COLON))
            {
                CL_TRY(expression());
            }
            if(match(Token::EQUAL))
            {
                if(kind != AstNodeKind::PARAMETER)
                {
                    if(kind == AstNodeKind::PARAMETER_VARARGS)
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"varargs parameter cannot have a default");
                    }
                    return Expected<int32_t>::raise_exception(
                        thread, L"SyntaxError",
                        L"kwargs parameter cannot have a default");
                }
                parameter_children.push_back(CL_TRY(expression()));
            }
            return Expected<int32_t>::ok(
                ast.emplace_back(kind, name_source_pos, parameter_children, v));
        }

        Expected<int32_t> parameters(ParameterSyntax syntax)
        {
            int32_t source_pos = source_pos_for_token();
            Token terminator =
                syntax == ParameterSyntax::Def ? Token::RPAR : Token::COLON;
            AstChildren posonly;
            AstChildren pos_or_kw;
            AstChildren vararg;
            AstChildren kwonly;
            AstChildren kwarg;
            bool seen_default = false;
            bool seen_slash = false;
            bool parsing_kwonly = false;
            bool seen_star = false;
            bool bare_star_needs_kwonly = false;
            while(peek() != terminator)
            {
                if(match(Token::SLASH))
                {
                    if(seen_slash || parsing_kwonly || pos_or_kw.empty())
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"invalid positional-only parameter separator");
                    }
                    seen_slash = true;
                    posonly = pos_or_kw;
                    pos_or_kw.clear();
                    if(!match(Token::COMMA))
                    {
                        if(peek() != terminator)
                        {
                            CL_TRY(propagate_tokenizer_error());
                            return Expected<int32_t>::raise_exception(
                                thread, L"SyntaxError",
                                syntax == ParameterSyntax::Def
                                    ? L"positional-only separator must be "
                                      L"followed by ',' or ')'"
                                    : L"positional-only separator must be "
                                      L"followed by ',' or ':'");
                        }
                        break;
                    }
                    if(peek() == terminator)
                    {
                        break;
                    }
                    continue;
                }
                if(match(Token::STAR))
                {
                    if(seen_star)
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"* argument may appear only once");
                    }
                    seen_star = true;
                    parsing_kwonly = true;
                    if(peek() == Token::NAME)
                    {
                        vararg.push_back(CL_TRY(parse_named_parameter(
                            AstNodeKind::PARAMETER_VARARGS, syntax)));
                    }
                    else if(peek() == terminator)
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"named arguments must follow bare *");
                    }
                    else
                    {
                        bare_star_needs_kwonly = true;
                    }
                    if(!match(Token::COMMA))
                    {
                        break;
                    }
                    if(peek() == terminator)
                    {
                        if(vararg.empty())
                        {
                            return Expected<int32_t>::raise_exception(
                                thread, L"SyntaxError",
                                L"named arguments must follow bare *");
                        }
                        break;
                    }
                    continue;
                }

                if(match(Token::DOUBLESTAR))
                {
                    if(bare_star_needs_kwonly)
                    {
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"named arguments must follow bare *");
                    }
                    kwarg.push_back(CL_TRY(parse_named_parameter(
                        AstNodeKind::PARAMETER_KWARGS, syntax)));
                    if(match(Token::COMMA) && peek() != terminator)
                    {
                        CL_TRY(propagate_tokenizer_error());
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"arguments cannot follow **kwargs");
                    }
                    break;
                }

                int32_t parameter = CL_TRY(
                    parse_named_parameter(AstNodeKind::PARAMETER, syntax));
                if(parsing_kwonly)
                {
                    bare_star_needs_kwonly = false;
                    kwonly.push_back(parameter);
                }
                else
                {
                    if(!ast.children[parameter].empty())
                    {
                        seen_default = true;
                    }
                    else if(seen_default)
                    {
                        CL_TRY(propagate_tokenizer_error());
                        return Expected<int32_t>::raise_exception(
                            thread, L"SyntaxError",
                            L"non-default argument follows default argument");
                    }
                    pos_or_kw.push_back(parameter);
                }

                if(!match(Token::COMMA))
                {
                    break;
                }
                if(peek() == terminator)
                {
                    break;
                }
            }

            AstChildren signature_children;
            signature_children.push_back(
                parameter_sequence(source_pos, posonly));
            signature_children.push_back(
                parameter_sequence(source_pos, pos_or_kw));
            signature_children.push_back(
                parameter_sequence(source_pos, vararg));
            signature_children.push_back(
                parameter_sequence(source_pos, kwonly));
            signature_children.push_back(parameter_sequence(source_pos, kwarg));
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::PARAMETER_SIGNATURE, source_pos,
                                 signature_children));
        }

        Expected<int32_t> if_stmt()
        {
            AstChildren children;
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::IF));
            children.push_back(CL_TRY(named_expression()));
            CL_TRY(consume(Token::COLON));
            children.push_back(CL_TRY(block()));
            while(peek() == Token::ELIF)
            {
                CL_TRY(consume(Token::ELIF));
                children.push_back(CL_TRY(named_expression()));
                CL_TRY(consume(Token::COLON));
                children.push_back(CL_TRY(block()));
            }
            if(peek() == Token::ELSE)
            {
                CL_TRY(consume(Token::ELSE));
                CL_TRY(consume(Token::COLON));
                children.push_back(CL_TRY(block()));
            }
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_IF, source_pos, children));
        }

        Expected<int32_t> class_def(int32_t decorators = -1)
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::CLASS));
            CL_TRY(consume(Token::NAME));
            std::wstring name = std::wstring(string_for_name_token(
                *ast.compilation_unit, source_pos_for_previous_token()));
            TValue<String> name_str =
                vm.get_or_create_interned_string_value(name);

            AstChildren children;
            int32_t bases = ast.emplace_back(AstNodeKind::PARAMETER_SEQUENCE,
                                             source_pos, AstChildren{});
            if(match(Token::LPAR))
            {
                bases = CL_TRY(args());
                CL_TRY(consume(Token::RPAR));
            }
            children.push_back(bases);

            CL_TRY(consume(Token::COLON));
            children.push_back(CL_TRY(block()));
            if(decorators >= 0)
                children.push_back(decorators);
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::STATEMENT_CLASS_DEF, source_pos,
                                 children, name_str));
        }

        Expected<int32_t> with_item()
        {
            int32_t source_pos = source_pos_for_token();
            AstChildren children;
            children.push_back(CL_TRY(expression()));
            if(match(Token::AS))
            {
                int32_t target = CL_TRY(star_expression());
                CL_TRY(propagate_tokenizer_error());
                CL_TRY(validate_assignment_target(target));
                children.push_back(target);
            }
            return Expected<int32_t>::ok(
                ast.emplace_back(AstNodeKind::WITH_ITEM, source_pos, children));
        }

        Expected<int32_t> with_stmt()
        {
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::WITH));
            AstChildren children;
            children.push_back(CL_TRY(with_item()));
            while(match(Token::COMMA))
            {
                children.push_back(CL_TRY(with_item()));
            }
            CL_TRY(consume(Token::COLON));
            children.push_back(CL_TRY(block()));
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_WITH, source_pos, children));
        }

        Expected<int32_t> for_stmt()
        {
            AstChildren children;
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::FOR));
            uint32_t target_start_pos = source_pos_for_token();
            int32_t target = -1;
            if(peek() == Token::NAME)
            {
                std::wstring name = std::wstring(string_for_name_token(
                    *ast.compilation_unit, source_pos_for_token()));
                TValue<String> v = vm.get_or_create_interned_string_value(name);
                target =
                    ast.emplace_back(AstNodeKind::EXPRESSION_VARIABLE_REFERENCE,
                                     source_pos_and_advance(), v);
                if(peek() == Token::COMMA)
                {
                    AstChildren target_children =
                        CL_TRY(sequence_until_stop_token(
                            target, &Parser::star_expression, Token::COMMA,
                            Token::IN));
                    target =
                        ast.emplace_back(AstNodeKind::EXPRESSION_TUPLE,
                                         target_start_pos, target_children);
                }
            }
            else
            {
                target = CL_TRY(star_expressions());
            }
            CL_TRY(validate_assignment_target(target));
            children.push_back(target);
            CL_TRY(consume(Token::IN));
            children.push_back(CL_TRY(expression()));
            CL_TRY(consume(Token::COLON));
            children.push_back(CL_TRY(block()));

            if(peek() == Token::ELSE)
            {
                CL_TRY(consume(Token::ELSE));
                CL_TRY(consume(Token::COLON));
                children.push_back(CL_TRY(block()));
            }
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_FOR, source_pos, children));
        }

        Expected<int32_t> try_stmt()
        {
            AstChildren children;
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::TRY));
            CL_TRY(consume(Token::COLON));
            children.push_back(CL_TRY(block()));

            if(peek() == Token::FINALLY)
            {
                int32_t finally_source_pos = source_pos_for_token();
                CL_TRY(consume(Token::FINALLY));
                CL_TRY(consume(Token::COLON));
                AstChildren finally_children;
                finally_children.push_back(CL_TRY(block()));
                children.push_back(
                    ast.emplace_back(AstNodeKind::STATEMENT_FINALLY_HANDLER,
                                     finally_source_pos, finally_children));
                return Expected<int32_t>::ok(ast.emplace_back(
                    AstNodeKind::STATEMENT_TRY, source_pos, children));
            }

            if(peek() != Token::EXCEPT)
            {
                return not_implemented(L"try statement without except");
            }

            bool saw_bare_except = false;
            while(peek() == Token::EXCEPT)
            {
                if(saw_bare_except)
                {
                    return not_implemented(L"except after bare except");
                }
                int32_t handler_source_pos = source_pos_for_token();
                CL_TRY(consume(Token::EXCEPT));
                AstChildren handler_children;
                if(peek() != Token::COLON)
                {
                    handler_children.push_back(CL_TRY(expression()));
                    if(match(Token::AS))
                    {
                        CL_TRY(consume(Token::NAME));
                        uint32_t name_source_pos =
                            source_pos_for_previous_token();
                        std::wstring name = std::wstring(string_for_name_token(
                            *ast.compilation_unit, name_source_pos));
                        TValue<String> v =
                            vm.get_or_create_interned_string_value(name);
                        handler_children.push_back(ast.emplace_back(
                            AstNodeKind::EXPRESSION_VARIABLE_REFERENCE,
                            name_source_pos, v));
                    }
                }
                else
                {
                    saw_bare_except = true;
                }
                CL_TRY(consume(Token::COLON));
                handler_children.push_back(CL_TRY(block()));
                children.push_back(
                    ast.emplace_back(AstNodeKind::STATEMENT_EXCEPT_HANDLER,
                                     handler_source_pos, handler_children));
            }
            if(peek() == Token::ELSE)
            {
                int32_t else_source_pos = source_pos_for_token();
                CL_TRY(consume(Token::ELSE));
                CL_TRY(consume(Token::COLON));
                AstChildren else_children;
                else_children.push_back(CL_TRY(block()));
                children.push_back(
                    ast.emplace_back(AstNodeKind::STATEMENT_ELSE_HANDLER,
                                     else_source_pos, else_children));
            }
            if(peek() == Token::FINALLY)
            {
                int32_t finally_source_pos = source_pos_for_token();
                CL_TRY(consume(Token::FINALLY));
                CL_TRY(consume(Token::COLON));
                AstChildren finally_children;
                finally_children.push_back(CL_TRY(block()));
                children.push_back(
                    ast.emplace_back(AstNodeKind::STATEMENT_FINALLY_HANDLER,
                                     finally_source_pos, finally_children));
            }

            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_TRY, source_pos, children));
        }

        Expected<int32_t> while_stmt()
        {
            AstChildren children;
            int32_t source_pos = source_pos_for_token();
            CL_TRY(consume(Token::WHILE));
            children.push_back(CL_TRY(named_expression()));
            CL_TRY(consume(Token::COLON));
            children.push_back(CL_TRY(block()));

            if(peek() == Token::ELSE)
            {
                CL_TRY(consume(Token::ELSE));
                CL_TRY(consume(Token::COLON));
                children.push_back(CL_TRY(block()));
            }
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_WHILE, source_pos, children));
        }

        Expected<int32_t> match_stmt()
        {
            return not_implemented(L"match statement");
        }

        Expected<int32_t> compound_statement()
        {
            switch(peek())
            {
                case Token::AT:
                    return decorated_definition();
                case Token::DEF:
                case Token::ASYNC:
                    return function_def();
                case Token::IF:
                    return if_stmt();
                case Token::CLASS:
                    return class_def();
                case Token::WITH:
                    return with_stmt();
                case Token::FOR:
                    return for_stmt();
                case Token::TRY:
                    return try_stmt();
                case Token::WHILE:
                    return while_stmt();

                default:
                    return match_stmt();
            }
        }

        Expected<int32_t> statement()
        {
            switch(peek())
            {
                case Token::DEF:
                case Token::AT:
                case Token::ASYNC:
                case Token::IF:
                case Token::CLASS:
                case Token::WITH:
                case Token::FOR:
                case Token::TRY:
                case Token::WHILE:
                    return compound_statement();

                default:
                    return simple_stmts();
            }
        }

        Expected<int32_t> statements()
        {
            int32_t source_pos = source_pos_for_token();
            AstChildren children;
            do
            {
                children.push_back(CL_TRY(statement()));
            }
            while(peek() != Token::DEDENT && peek() != Token::ENDMARKER);
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_SEQUENCE, source_pos, children));
        }

        Expected<int32_t> file()
        {
            while(match(Token::NEWLINE))
            {
            }
            int32_t source_pos = source_pos_for_token();
            int32_t idx = -1;
            if(!is_at_end())
            {
                idx = CL_TRY(statements());
            }
            else
            {
                idx = ast.emplace_back(AstNodeKind::STATEMENT_SEQUENCE,
                                       source_pos, AstChildren{});
            }
            CL_TRY(consume(Token::ENDMARKER));
            return Expected<int32_t>::ok(idx);
        }

        Expected<int32_t> interactive()
        {
            while(match(Token::NEWLINE))
            {
            }
            int32_t source_pos = source_pos_for_token();
            AstChildren children;
            if(!is_at_end())
            {
                children.push_back(CL_TRY(statement()));
            }
            while(match(Token::NEWLINE))
            {
            }
            CL_TRY(consume(Token::ENDMARKER));
            return Expected<int32_t>::ok(ast.emplace_back(
                AstNodeKind::STATEMENT_SEQUENCE, source_pos, children));
        }

        Expected<int32_t> eval()
        {
            int32_t result = CL_TRY(expressions());
            while(match(Token::NEWLINE))
            {
            }

            CL_TRY(consume(Token::ENDMARKER));
            return Expected<int32_t>::ok(result);
        }
    };

    Expected<AstVector>
    parse(ThreadState *thread, const TokenVector &tv, StartRule start_rule,
          CompileContinuationInfo *compile_continuation_info)
    {
        Parser parser(thread, tv, start_rule, compile_continuation_info);
        return parser.parse();
    }

}  // namespace cl
