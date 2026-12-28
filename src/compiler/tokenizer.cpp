#include "compiler/tokenizer.h"
#include "compiler/compilation_unit.h"
#include "compiler/token.h"
#include <absl/container/flat_hash_map.h>
#include <algorithm>
#include <cassert>
#include <ctre-unicode.hpp>
#include <limits>
#include <optional>
#include <string_view>

namespace cl
{

    static constexpr auto name_pattern = ctll::fixed_string{"^\\w+"};
    static constexpr auto name_re = ctre::re<name_pattern>();

    static constexpr auto int_number_pattern =
        ctll::fixed_string{"^("
                           "(0[xX](?:_?[0-9a-fA-F])+)"  // hexadecimal
                           "|"
                           "(0[bB](?:_?[01])+)"  // binary
                           "|"
                           "(0[oO](?:_?[0-7])+)"  // octal
                           "|"
                           "(?:0(?:_?0)*|[1-9](?:_?[0-9])*)"
                           ")"};
    static constexpr auto int_number_re = ctre::re<int_number_pattern>();

    static constexpr auto float_number_pattern = ctll::fixed_string{
        "^("
        "((?:[0-9](?:_?[0-9])*)?\\.[0-9](?:_?[0-9])*|"
        "[0-9](?:_?[0-9])*\\.)(?:[eE](?:\\+|-)?[0-9](?:_?[0-9])*)?"
        "|"
        "[0-9](?:_?[0-9])*[eE](?:\\+|-)?[0-9](?:_?[0-9])*)"};
    static constexpr auto float_number_re = ctre::re<float_number_pattern>();

    enum StringPrefixFlag : unsigned
    {
        BytesPrefix = 1 << 0,
        RawPrefix = 1 << 1,
        UnicodePrefix = 1 << 2,
        FormatPrefix = 1 << 3,
        TemplatePrefix = 1 << 4,
    };

    static unsigned string_prefix_flag(wchar_t c)
    {
        switch(c)
        {
            case L'b':
            case L'B':
                return BytesPrefix;
            case L'r':
            case L'R':
                return RawPrefix;
            case L'u':
            case L'U':
                return UnicodePrefix;
            case L'f':
            case L'F':
                return FormatPrefix;
            case L't':
            case L'T':
                return TemplatePrefix;
            default:
                return 0;
        }
    }

    struct StringPrefixScan
    {
        size_t quote_offset;
        std::wstring_view error_message;
    };

    static std::optional<StringPrefixScan>
    scan_string_prefix(std::wstring_view s)
    {
        unsigned flags = 0;
        size_t offset = 0;
        for(; offset < s.size(); ++offset)
        {
            wchar_t c = s[offset];
            if(c == L'\'' || c == L'"')
            {
                break;
            }
            unsigned flag = string_prefix_flag(c);
            if(flag == 0 || (flags & flag) != 0)
            {
                return std::nullopt;
            }
            flags |= flag;
        }
        if(offset == s.size())
        {
            return std::nullopt;
        }

        if(offset > 1)
        {
            // Check in CPython's diagnostic order when several pairs conflict.
            static constexpr struct
            {
                unsigned flags;
                std::wstring_view message;
            } incompatible_pairs[] = {
                {UnicodePrefix | BytesPrefix,
                 L"'u' and 'b' prefixes are incompatible"},
                {UnicodePrefix | RawPrefix,
                 L"'u' and 'r' prefixes are incompatible"},
                {UnicodePrefix | FormatPrefix,
                 L"'u' and 'f' prefixes are incompatible"},
                {UnicodePrefix | TemplatePrefix,
                 L"'u' and 't' prefixes are incompatible"},
                {BytesPrefix | FormatPrefix,
                 L"'b' and 'f' prefixes are incompatible"},
                {BytesPrefix | TemplatePrefix,
                 L"'b' and 't' prefixes are incompatible"},
                {FormatPrefix | TemplatePrefix,
                 L"'f' and 't' prefixes are incompatible"},
            };
            for(const auto &pair: incompatible_pairs)
            {
                if((flags & pair.flags) == pair.flags)
                {
                    return StringPrefixScan{offset, pair.message};
                }
            }
        }

        // Recognize f/t only for incompatible-prefix diagnostics.
        if((flags & (FormatPrefix | TemplatePrefix)) != 0)
        {
            return std::nullopt;
        }
        return StringPrefixScan{offset, {}};
    }

    struct StringTokenScan
    {
        Token token;
        size_t length;
    };

    static std::optional<StringTokenScan>
    scan_string_literal(std::wstring_view s)
    {
        std::optional<StringPrefixScan> prefix = scan_string_prefix(s);
        if(!prefix)
        {
            return std::nullopt;
        }
        if(!prefix->error_message.empty())
        {
            return StringTokenScan{Token::ERRORTOKEN_INVALID_STRING_PREFIX,
                                   s.size()};
        }

        size_t prefix_len = prefix->quote_offset;
        wchar_t quote = s[prefix_len];
        size_t quote_len = 1;
        if(prefix_len + 2 < s.size() && s[prefix_len + 1] == quote &&
           s[prefix_len + 2] == quote)
        {
            quote_len = 3;
        }

        bool escaped = false;
        for(size_t i = prefix_len + quote_len; i < s.size(); ++i)
        {
            wchar_t c = s[i];
            if(escaped)
            {
                escaped = false;
                if(quote_len == 1 && (c == L'\n' || c == L'\r'))
                {
                    if(c == L'\r' && i + 1 < s.size() && s[i + 1] == L'\n')
                    {
                        ++i;
                    }
                    if(i + 1 == s.size())
                    {
                        return StringTokenScan{
                            Token::ERRORTOKEN_STRING_LINE_JOIN_EOF, s.size()};
                    }
                }
                continue;
            }

            if(quote_len == 1 && (c == L'\n' || c == L'\r'))
            {
                return StringTokenScan{Token::ERRORTOKEN_UNTERMINATED_STRING,
                                       i};
            }

            if(c == L'\\')
            {
                escaped = true;
                continue;
            }

            if(c == quote)
            {
                if(quote_len == 1)
                {
                    return StringTokenScan{Token::STRING, i + 1};
                }
                if(i + 2 < s.size() && s[i + 1] == quote && s[i + 2] == quote)
                {
                    return StringTokenScan{Token::STRING, i + 3};
                }
            }
        }

        if(quote_len == 3)
        {
            return StringTokenScan{Token::ERRORTOKEN_UNTERMINATED_TRIPLE_STRING,
                                   s.size()};
        }
        return StringTokenScan{Token::ERRORTOKEN_UNTERMINATED_STRING, s.size()};
    }

    std::wstring_view string_for_name_token(const CompilationUnit &cu,
                                            uint32_t offset)
    {
        std::wstring_view s = cu.get_source_view().substr(offset);
        auto m = name_re.search(s);
        if(m)
        {
            return std::wstring_view(m);
        }
        return std::wstring_view();
    }

    std::wstring_view string_for_int_number_token(const CompilationUnit &cu,
                                                  uint32_t offset)
    {
        std::wstring_view s = cu.get_source_view().substr(offset);
        auto m = int_number_re.search(s);
        if(m)
        {
            return std::wstring_view(m);
        }
        return std::wstring_view();
    }

    std::wstring_view string_for_float_number_token(const CompilationUnit &cu,
                                                    uint32_t offset)
    {
        std::wstring_view s = cu.get_source_view().substr(offset);
        auto m = float_number_re.search(s);
        if(m)
        {
            return std::wstring_view(m);
        }
        return std::wstring_view();
    }

    std::wstring_view string_for_number_token(const CompilationUnit &cu,
                                              uint32_t offset)
    {
        std::wstring_view m = string_for_float_number_token(cu, offset);
        if(!m.empty())
        {
            return m;
        }
        return string_for_int_number_token(cu, offset);
    }

    static std::wstring_view radix_literal_error(std::wstring_view spelling)
    {
        if(spelling.size() < 2 || spelling.front() != L'0')
            return {};

        switch(spelling[1])
        {
            case L'x':
            case L'X':
                return L"invalid hexadecimal literal";
            case L'o':
            case L'O':
                return L"invalid octal literal";
            case L'b':
            case L'B':
                return L"invalid binary literal";
            default:
                return {};
        }
    }

    std::wstring_view invalid_number_literal_message(const CompilationUnit &cu,
                                                     uint32_t offset)
    {
        std::wstring_view radix_error =
            radix_literal_error(cu.get_source_view().substr(offset));
        return radix_error.empty() ? L"invalid decimal literal" : radix_error;
    }

    static bool has_invalid_number_suffix(const CompilationUnit &cu,
                                          uint32_t offset,
                                          std::wstring_view number)
    {
        std::wstring_view source = cu.get_source_view().substr(offset);
        std::wstring_view suffix = source.substr(number.size());
        if(suffix.empty())
            return false;

        wchar_t first = suffix.front();
        if(!(first >= L'a' && first <= L'z') &&
           !(first >= L'A' && first <= L'Z') && first != L'_')
            return false;

        // Leave incomplete radix prefixes to the existing tokenization path.
        if(number == L"0" && !radix_literal_error(source).empty())
            return false;

        // Leave imaginary-looking spellings and underscore-digit tails to
        // the existing tokenization path.
        if((first == L'j' || first == L'J') &&
           radix_literal_error(number).empty())
            return false;
        if(first == L'_' && suffix.size() > 1 && suffix[1] >= L'0' &&
           suffix[1] <= L'9')
            return false;

        std::wstring_view name =
            string_for_name_token(cu, offset + number.size());
        return name != L"and" && name != L"else" && name != L"for" &&
               name != L"if" && name != L"in" && name != L"is" &&
               name != L"not" && name != L"or";
    }

    std::wstring_view string_for_string_token(const CompilationUnit &cu,
                                              uint32_t offset)
    {
        std::wstring_view s = cu.get_source_view().substr(offset);
        std::optional<StringTokenScan> scan = scan_string_literal(s);
        if(scan && scan->token == Token::STRING)
        {
            return s.substr(0, scan->length);
        }
        return std::wstring_view();
    }

    std::wstring_view invalid_string_prefix_message(const CompilationUnit &cu,
                                                    uint32_t offset)
    {
        std::optional<StringPrefixScan> prefix =
            scan_string_prefix(cu.get_source_view().substr(offset));
        assert(prefix && !prefix->error_message.empty());
        return prefix->error_message;
    }

    static absl::flat_hash_map<std::wstring_view, Token>
    make_keyword_token_map()
    {
        using namespace std::literals;

        absl::flat_hash_map<std::wstring_view, Token> keywords = {
            {L"False"sv, Token::FALSE},
            {L"None"sv, Token::NONE},
            {L"True"sv, Token::TRUE},

            {L"and"sv, Token::AND},
            {L"as"sv, Token::AS},
            {L"assert"sv, Token::ASSERT},
            {L"await"sv, Token::AWAIT},
            {L"async"sv, Token::ASYNC},
            {L"break"sv, Token::BREAK},
            {L"class"sv, Token::CLASS},
            {L"continue"sv, Token::CONTINUE},
            {L"def"sv, Token::DEF},
            {L"del"sv, Token::DEL},
            {L"elif"sv, Token::ELIF},
            {L"else"sv, Token::ELSE},
            {L"except"sv, Token::EXCEPT},
            {L"finally"sv, Token::FINALLY},
            {L"for"sv, Token::FOR},
            {L"from"sv, Token::FROM},
            {L"global"sv, Token::GLOBAL},
            {L"if"sv, Token::IF},
            {L"import"sv, Token::IMPORT},
            {L"in"sv, Token::IN},
            {L"is"sv, Token::IS},
            {L"lambda"sv, Token::LAMBDA},
            {L"nonlocal"sv, Token::NONLOCAL},
            {L"not"sv, Token::NOT},
            {L"or"sv, Token::OR},
            {L"pass"sv, Token::PASS},
            {L"raise"sv, Token::RAISE},
            {L"return"sv, Token::RETURN},
            {L"try"sv, Token::TRY},
            {L"while"sv, Token::WHILE},
            {L"with"sv, Token::WITH},
            {L"yield"sv, Token::YIELD},
        };
        return keywords;
    }

    Expected<TokenVector> tokenize(ThreadState *thread, CompilationUnit &cu)
    {
        const std::wstring &source_code = cu.source_code;
        TokenVector tokens(&cu);

        absl::flat_hash_map<std::wstring_view, Token> keywords =
            make_keyword_token_map();

        std::vector<uint32_t> indents;
        indents.push_back(0);
        if(source_code.size() > std::numeric_limits<uint32_t>::max())
        {
            return Expected<TokenVector>::raise_exception(
                thread, L"SyntaxError", L"source file too large");
        }
        uint32_t pos = 0;
        uint32_t end = source_code.size();
        uint32_t bracket_depth = 0;
        static constexpr uint32_t tabsize = 8;

        auto emit_number = [&](Token kind, std::wstring_view number) {
            if(has_invalid_number_suffix(cu, pos, number))
            {
                tokens.emplace_back(Token::ERRORTOKEN_INVALID_NUMBER_LITERAL,
                                    pos);
                pos = end;
                return;
            }
            tokens.emplace_back(kind, pos);
            pos += number.size();
        };

        auto consume_line_join = [&] {
            const uint32_t follower = ++pos;
            if(pos < end && source_code[pos] == L'\r')
            {
                ++pos;
            }
            if(pos < end && source_code[pos] == L'\n')
            {
                ++pos;
            }

            if(pos == end || pos == follower)
            {
                tokens.emplace_back(pos == end
                                        ? Token::ERRORTOKEN_LINE_JOIN_EOF
                                        : Token::ERRORTOKEN_INVALID_LINE_JOIN,
                                    follower);
                pos = end;
            }
        };

        enum
        {
            START_LINE,
            NORMAL,
        } state = START_LINE;

        while(pos < end)
        {
            switch(state)
            {
                case START_LINE:
                    {
                        uint32_t column = 0;
                        uint32_t continued_column = 0;
                        while(pos < end)
                        {
                            wchar_t c = source_code[pos];
                            if(c == ' ')
                            {
                                ++column;
                            }
                            else if(c == '\t')
                            {
                                column = (column / tabsize + 1) * tabsize;
                            }
                            else if(c == '\f')
                            {
                                column = 0;
                            }
                            else if(c == '\\')
                            {
                                // Keep the first nonzero indentation before a
                                // join, as CPython does.
                                if(continued_column == 0)
                                {
                                    continued_column = column;
                                }
                                consume_line_join();
                                continue;
                            }
                            else
                            {
                                break;
                            }
                            ++pos;
                        }
                        if(pos == end)
                            break;

                        wchar_t c = source_code[pos];
                        if(c == '#' || c == '\r' || c == '\n')
                        {
                            // comments or blank lines don't count for the
                            // indentation algorithm
                            state = NORMAL;
                            break;
                        }

                        if(continued_column != 0)
                        {
                            column = continued_column;
                        }
                        if(column > indents.back())
                        {
                            indents.push_back(column);
                            tokens.emplace_back(Token::INDENT, pos);
                        }

                        if(column < indents.back())
                        {
                            if(std::find(indents.begin(), indents.end(),
                                         column) == indents.end())
                            {
                                std::wstring message =
                                    L"unindent does not match any outer "
                                    L"indentation level " +
                                    std::to_wstring(column);
                                return Expected<TokenVector>::raise_exception(
                                    thread, L"IndentationError",
                                    message.c_str());
                            }

                            while(column < indents.back())
                            {
                                indents.pop_back();
                                tokens.emplace_back(Token::DEDENT, pos);
                            }
                        }

                        state = NORMAL;

                        break;
                    }
                case NORMAL:
                    {
                        wchar_t c = source_code[pos];
                        wchar_t c2 = pos + 1 < end ? source_code[pos + 1] : 0;
                        wchar_t c3 = pos + 2 < end ? source_code[pos + 2] : 0;
                        bool c2_equal = (c2 == '=');
                        switch(c)
                        {
                            case '(':
                                ++bracket_depth;
                                tokens.emplace_back(Token::LPAR, pos++);
                                break;
                            case ')':
                                if(bracket_depth > 0)
                                {
                                    --bracket_depth;
                                }
                                tokens.emplace_back(Token::RPAR, pos++);
                                break;
                            case '[':
                                ++bracket_depth;
                                tokens.emplace_back(Token::LSQB, pos++);
                                break;
                            case ']':
                                if(bracket_depth > 0)
                                {
                                    --bracket_depth;
                                }
                                tokens.emplace_back(Token::RSQB, pos++);
                                break;

                            case ':':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::COLONEQUAL, pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::COLON, pos++);
                                }
                                break;

                            case ',':
                                tokens.emplace_back(Token::COMMA, pos++);
                                break;
                            case ';':
                                tokens.emplace_back(Token::SEMI, pos++);
                                break;

                            case '+':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::PLUSEQUAL, pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::PLUS, pos++);
                                }
                                break;
                            case '-':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::MINEQUAL, pos);
                                    pos += 2;
                                }
                                else if(c2 == '>')
                                {
                                    tokens.emplace_back(Token::RARROW, pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::MINUS, pos++);
                                }
                                break;
                            case '*':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::STAREQUAL, pos);
                                    pos += 2;
                                }
                                else if(c2 == '*')
                                {
                                    if(c3 == '=')
                                    {
                                        tokens.emplace_back(
                                            Token::DOUBLESTAREQUAL, pos);
                                        pos += 3;
                                    }
                                    else
                                    {
                                        tokens.emplace_back(Token::DOUBLESTAR,
                                                            pos);
                                        pos += 2;
                                    }
                                }
                                else
                                {
                                    tokens.emplace_back(Token::STAR, pos++);
                                }
                                break;
                            case '/':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::SLASHEQUAL, pos);
                                    pos += 2;
                                }
                                else if(c2 == '/')
                                {
                                    if(c3 == '=')
                                    {
                                        tokens.emplace_back(
                                            Token::DOUBLESLASHEQUAL, pos);
                                        pos += 3;
                                    }
                                    else
                                    {
                                        tokens.emplace_back(Token::DOUBLESLASH,
                                                            pos);
                                        pos += 2;
                                    }
                                }
                                else
                                {
                                    tokens.emplace_back(Token::SLASH, pos++);
                                }
                                break;
                            case '|':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::VBAREQUAL, pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::VBAR, pos++);
                                }
                                break;
                            case '&':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::AMPEREQUAL, pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::AMPER, pos++);
                                }
                                break;

                            case '<':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::LESSEQUAL, pos);
                                    pos += 2;
                                }
                                else if(c2 == '<')
                                {
                                    if(c3 == '=')
                                    {
                                        tokens.emplace_back(
                                            Token::LEFTSHIFTEQUAL, pos);
                                        pos += 3;
                                    }
                                    else
                                    {
                                        tokens.emplace_back(Token::LEFTSHIFT,
                                                            pos);
                                        pos += 2;
                                    }
                                }
                                else
                                {
                                    tokens.emplace_back(Token::LESS, pos++);
                                }
                                break;
                            case '>':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::GREATEREQUAL,
                                                        pos);
                                    pos += 2;
                                }
                                else if(c2 == '>')
                                {
                                    if(c3 == '=')
                                    {
                                        tokens.emplace_back(
                                            Token::RIGHTSHIFTEQUAL, pos);
                                        pos += 3;
                                    }
                                    else
                                    {
                                        tokens.emplace_back(Token::RIGHTSHIFT,
                                                            pos);
                                        pos += 2;
                                    }
                                }
                                else
                                {
                                    tokens.emplace_back(Token::GREATER, pos++);
                                }
                                break;

                            case '=':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::EQEQUAL, pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::EQUAL, pos++);
                                }
                                break;

                            case '.':
                                if(c2 == '.' && c3 == '.')
                                {
                                    tokens.emplace_back(Token::ELLIPSIS, pos);
                                    pos += 3;
                                }
                                else if(c2 >= L'0' && c2 <= L'9')
                                {
                                    std::wstring_view m =
                                        string_for_float_number_token(cu, pos);
                                    emit_number(Token::FLOAT_NUMBER, m);
                                }
                                else
                                {
                                    tokens.emplace_back(Token::DOT, pos++);
                                }
                                break;

                            case '%':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::PERCENTEQUAL,
                                                        pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::PERCENT, pos++);
                                }
                                break;

                            case '{':
                                ++bracket_depth;
                                tokens.emplace_back(Token::LBRACE, pos++);
                                break;
                            case '}':
                                if(bracket_depth > 0)
                                {
                                    --bracket_depth;
                                }
                                tokens.emplace_back(Token::RBRACE, pos++);
                                break;

                            case '!':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::NOTEQUAL, pos);
                                    pos += 2;
                                }
                                else
                                {

                                    tokens.emplace_back(Token::EXCLAMATION,
                                                        pos++);
                                }
                                break;

                            case '~':
                                tokens.emplace_back(Token::TILDE, pos++);
                                break;

                            case '^':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::CIRCUMFLEXEQUAL,
                                                        pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::CIRCUMFLEX,
                                                        pos++);
                                }
                                break;

                            case '@':
                                if(c2_equal)
                                {
                                    tokens.emplace_back(Token::ATEQUAL, pos);
                                    pos += 2;
                                }
                                else
                                {
                                    tokens.emplace_back(Token::AT, pos++);
                                }
                                break;
                            case '\\':
                                consume_line_join();
                                break;
                            case '\n':
                            case '\r':
                                if(bracket_depth > 0)
                                {
                                    while(pos < end &&
                                          (source_code[pos] == '\n' ||
                                           source_code[pos] == '\r'))
                                    {
                                        ++pos;
                                    }
                                    break;
                                }
                                if(tokens.size() == 0 ||
                                   tokens.tokens.back() != Token::NEWLINE)
                                {
                                    tokens.emplace_back(Token::NEWLINE, pos);
                                }
                                while(pos < end && (source_code[pos] == '\n' ||
                                                    source_code[pos] == '\r'))
                                {
                                    ++pos;
                                }
                                state = START_LINE;
                                break;

                            case ' ':
                            case '\f':
                            case '\t':
                                // skip over whitespace
                                ++pos;
                                break;

                            case '#':
                                // skip over comments until end of line
                                do
                                {
                                    ++pos;
                                }
                                while(pos < end && source_code[pos] != '\n' &&
                                      source_code[pos] != '\r');
                                break;

                            default:
                                {
                                    {
                                        if(std::optional<StringTokenScan> scan =
                                               scan_string_literal(
                                                   std::wstring_view(
                                                       source_code)
                                                       .substr(pos)))
                                        {
                                            tokens.emplace_back(scan->token,
                                                                pos);
                                            pos += scan->length;
                                            break;
                                        }
                                    }

                                    {
                                        std::wstring_view m =
                                            string_for_float_number_token(cu,
                                                                          pos);
                                        if(!m.empty())
                                        {
                                            emit_number(Token::FLOAT_NUMBER, m);
                                            break;
                                        }
                                    }

                                    {
                                        std::wstring_view m =
                                            string_for_int_number_token(cu,
                                                                        pos);
                                        if(!m.empty())
                                        {
                                            emit_number(Token::INT_NUMBER, m);
                                            break;
                                        }
                                    }

                                    {
                                        std::wstring_view m =
                                            string_for_name_token(cu, pos);
                                        if(!m.empty())
                                        {
                                            Token t = Token::NAME;
                                            auto it = keywords.find(m);
                                            if(it != keywords.end())
                                            {
                                                t = it->second;
                                            }
                                            tokens.emplace_back(t, pos);
                                            pos += m.size();
                                            break;
                                        }
                                    }

                                    tokens.emplace_back(
                                        Token::ERRORTOKEN_INVALID_CHARACTER,
                                        pos++);
                                }
                        }
                        break;
                    }
            }
        }

        if(bracket_depth > 0)
        {
            tokens.emplace_back(Token::ERRORTOKEN_OPEN_BRACKET_EOF, end);
        }
        else if(tokens.size() == 0 || tokens.tokens.back() != Token::NEWLINE)
        {
            // terminate with a newline if not there already
            tokens.emplace_back(Token::NEWLINE, end);
        }
        while(indents.size() > 1)
        {
            indents.pop_back();
            tokens.emplace_back(Token::DEDENT, end);
        }

        tokens.emplace_back(Token::ENDMARKER, end);

        return Expected<TokenVector>::ok(std::move(tokens));
    }

}  // namespace cl
