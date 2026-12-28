#include "builtin_types/str.h"
#include "compiler/compilation_unit.h"
#include "compiler/token_print.h"
#include "compiler/tokenizer.h"
#include "runtime/exception_object.h"
#include "test_helpers.h"
#include <gtest/gtest.h>
#include <vector>

using namespace cl;

static void expect_number_spellings(const wchar_t *source,
                                    const std::vector<std::wstring> &expected)
{
    test::VmTestContext context;
    CompilationUnit input(source);
    TokenVector tv = tokenize(context.thread(), input).value();

    std::vector<std::wstring> actual;
    for(size_t i = 0; i < tv.tokens.size(); ++i)
    {
        if(tv.tokens[i] == Token::INT_NUMBER ||
           tv.tokens[i] == Token::FLOAT_NUMBER)
        {
            actual.emplace_back(
                string_for_number_token(input, tv.source_offsets[i]));
        }
    }

    EXPECT_EQ(expected, actual);
}

static void expect_tokenize_error(const wchar_t *source,
                                  const wchar_t *expected_type_name,
                                  const wchar_t *expected_message)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    CompilationUnit input(source);
    Expected<TokenVector> result = tokenize(context.thread(), input);
    EXPECT_TRUE(result.has_exception());
    ASSERT_EQ(PendingExceptionKind::Object,
              context.thread()->pending_exception_kind());
    TValue<Exception> exception = context.thread()->pending_exception_object();
    EXPECT_EQ(std::wstring(expected_type_name),
              string_as_wchar_t(
                  exception.extract()->get_shape()->get_class()->get_name()));
    EXPECT_EQ(std::wstring(expected_message),
              string_as_wchar_t(cl::test::native_exception_message(exception)));
}

TEST(Tokenizer, simple)
{
    test::VmTestContext context;
    CompilationUnit input(L"amiga + windows");
    std::vector<Token> expected_tokens = {Token::NAME, Token::PLUS, Token::NAME,
                                          Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, simple2)
{
    test::VmTestContext context;
    CompilationUnit input(L"12 + 345");
    std::vector<Token> expected_tokens = {Token::INT_NUMBER, Token::PLUS,
                                          Token::INT_NUMBER, Token::NEWLINE,
                                          Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, radix_integer_can_be_immediately_followed_by_keyword)
{
    test::VmTestContext context;
    CompilationUnit input(L"0x1or 2\n");
    std::vector<Token> expected_tokens = {Token::INT_NUMBER, Token::OR,
                                          Token::INT_NUMBER, Token::NEWLINE,
                                          Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, unterminated_single_string_emits_error_token)
{
    test::VmTestContext context;
    CompilationUnit input(L"x = \"abc\n");
    std::vector<Token> expected_tokens = {Token::NAME, Token::EQUAL,
                                          Token::ERRORTOKEN_UNTERMINATED_STRING,
                                          Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, invalid_character_emits_error_token)
{
    test::VmTestContext context;
    CompilationUnit input(L"\u2764\ufe0f\n");
    std::vector<Token> expected_tokens = {Token::ERRORTOKEN_INVALID_CHARACTER,
                                          Token::ERRORTOKEN_INVALID_CHARACTER,
                                          Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, unterminated_triple_string_emits_error_token)
{
    test::VmTestContext context;
    CompilationUnit input(L"x = \"\"\"abc\n");
    std::vector<Token> expected_tokens = {
        Token::NAME, Token::EQUAL, Token::ERRORTOKEN_UNTERMINATED_TRIPLE_STRING,
        Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, open_bracket_at_eof_emits_error_token)
{
    test::VmTestContext context;
    CompilationUnit input(L"x = (1 +\n");
    std::vector<Token> expected_tokens = {
        Token::NAME,       Token::EQUAL, Token::LPAR,
        Token::INT_NUMBER, Token::PLUS,  Token::ERRORTOKEN_OPEN_BRACKET_EOF,
        Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, number_formats)
{
    test::VmTestContext context;
    CompilationUnit input(L"0xff + 0b1010 + 0o77 + 1_000_000");
    std::vector<Token> expected_tokens = {
        Token::INT_NUMBER, Token::PLUS,       Token::INT_NUMBER,
        Token::PLUS,       Token::INT_NUMBER, Token::PLUS,
        Token::INT_NUMBER, Token::NEWLINE,    Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
    expect_number_spellings(L"0xff + 0b1010 + 0o77 + 1_000_000",
                            {L"0xff", L"0b1010", L"0o77", L"1_000_000"});
}

TEST(Tokenizer, float_number_formats)
{
    test::VmTestContext context;
    CompilationUnit input(L"1.0 + 1. + .5 + 1e3 + 1E3 + 1.2e-3 + 1_2.3_4");
    std::vector<Token> expected_tokens = {
        Token::FLOAT_NUMBER, Token::PLUS,    Token::FLOAT_NUMBER, Token::PLUS,
        Token::FLOAT_NUMBER, Token::PLUS,    Token::FLOAT_NUMBER, Token::PLUS,
        Token::FLOAT_NUMBER, Token::PLUS,    Token::FLOAT_NUMBER, Token::PLUS,
        Token::FLOAT_NUMBER, Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
    expect_number_spellings(
        L"1.0 + 1. + .5 + 1e3 + 1E3 + 1.2e-3 + 1_2.3_4",
        {L"1.0", L"1.", L".5", L"1e3", L"1E3", L"1.2e-3", L"1_2.3_4"});
}

TEST(Tokenizer, invalid_float_exponent_emits_number_error_token)
{
    test::VmTestContext context;
    CompilationUnit input(L"1e+");
    std::vector<Token> expected_tokens = {
        Token::ERRORTOKEN_INVALID_NUMBER_LITERAL, Token::NEWLINE,
        Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, factorial)
{
    test::VmTestContext context;
    std::wstring source = L"def recur_factorial(n):\n"
                          "    if n == 1:\n"
                          "        return n\n"
                          "    else:\n"
                          "        return n*recur_factorial(n-1)\n";

    CompilationUnit input(source);
    std::vector<Token> expected_tokens = {
        Token::DEF,     Token::NAME,    Token::LPAR,       Token::NAME,
        Token::RPAR,    Token::COLON,   Token::NEWLINE,    Token::INDENT,
        Token::IF,      Token::NAME,    Token::EQEQUAL,    Token::INT_NUMBER,
        Token::COLON,   Token::NEWLINE, Token::INDENT,     Token::RETURN,
        Token::NAME,    Token::NEWLINE, Token::DEDENT,     Token::ELSE,
        Token::COLON,   Token::NEWLINE, Token::INDENT,     Token::RETURN,
        Token::NAME,    Token::STAR,    Token::NAME,       Token::LPAR,
        Token::NAME,    Token::MINUS,   Token::INT_NUMBER, Token::RPAR,
        Token::NEWLINE, Token::DEDENT,  Token::DEDENT,     Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, factorial_with_comments)
{
    test::VmTestContext context;
    std::wstring source = L" #zomg\n"
                          "def recur_factorial(n):\n"
                          "    if n == 1:#rofl\n"
                          "        return n\n"
                          "    else:\n"
                          "        return n*recur_factorial(n-1)\n";

    CompilationUnit input(source);
    std::vector<Token> expected_tokens = {
        Token::NEWLINE,    Token::DEF,     Token::NAME,    Token::LPAR,
        Token::NAME,       Token::RPAR,    Token::COLON,   Token::NEWLINE,
        Token::INDENT,     Token::IF,      Token::NAME,    Token::EQEQUAL,
        Token::INT_NUMBER, Token::COLON,   Token::NEWLINE, Token::INDENT,
        Token::RETURN,     Token::NAME,    Token::NEWLINE, Token::DEDENT,
        Token::ELSE,       Token::COLON,   Token::NEWLINE, Token::INDENT,
        Token::RETURN,     Token::NAME,    Token::STAR,    Token::NAME,
        Token::LPAR,       Token::NAME,    Token::MINUS,   Token::INT_NUMBER,
        Token::RPAR,       Token::NEWLINE, Token::DEDENT,  Token::DEDENT,
        Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, simple_strings)
{
    test::VmTestContext context;
    std::wstring source = L"\"abc\" \"def\"\n";
    CompilationUnit input(source);
    std::vector<Token> expected_tokens = {Token::STRING, Token::STRING,
                                          Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, strings_support_prefixes_single_quotes_and_escapes)
{
    test::VmTestContext context;
    CompilationUnit input(
        L"'a\\'b' \"line\\n\" r\"raw\\\\n\" u'uni\\u263A' b'bytes' br'raw'\n");
    std::vector<Token> expected_tokens = {
        Token::STRING, Token::STRING, Token::STRING,  Token::STRING,
        Token::STRING, Token::STRING, Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);

    std::vector<std::wstring> expected_spellings = {
        L"'a\\'b'",       L"\"line\\n\"", L"r\"raw\\\\n\"",
        L"u'uni\\u263A'", L"b'bytes'",    L"br'raw'"};
    std::vector<std::wstring> actual_spellings;
    for(size_t i = 0; i < tv.tokens.size(); ++i)
    {
        if(tv.tokens[i] == Token::STRING)
        {
            actual_spellings.emplace_back(
                string_for_string_token(input, tv.source_offsets[i]));
        }
    }
    EXPECT_EQ(expected_spellings, actual_spellings);
}

TEST(Tokenizer, triple_quoted_strings_may_span_lines)
{
    test::VmTestContext context;
    CompilationUnit input(L"\"\"\"first\n"
                          L"second\"\"\"\n"
                          L"r'''raw\n"
                          L"text'''\n");
    std::vector<Token> expected_tokens = {Token::STRING, Token::NEWLINE,
                                          Token::STRING, Token::NEWLINE,
                                          Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);

    std::vector<std::wstring> expected_spellings = {
        L"\"\"\"first\nsecond\"\"\"", L"r'''raw\ntext'''"};
    std::vector<std::wstring> actual_spellings;
    for(size_t i = 0; i < tv.tokens.size(); ++i)
    {
        if(tv.tokens[i] == Token::STRING)
        {
            actual_spellings.emplace_back(
                string_for_string_token(input, tv.source_offsets[i]));
        }
    }
    EXPECT_EQ(expected_spellings, actual_spellings);
}

TEST(Tokenizer, short_string_line_joins_preserve_spelling_and_offsets)
{
    test::VmTestContext context;
    for(std::wstring_view newline: {L"\n", L"\r\n", L"\r"})
    {
        std::wstring literal = L"r'a\\";
        literal += newline;
        literal += L"  b'";
        CompilationUnit input(literal + L"'c'\n");
        TokenVector tv = tokenize(context.thread(), input).value();
        uint32_t adjacent_offset = literal.size();

        EXPECT_EQ(tv.tokens, (std::vector{Token::STRING, Token::STRING,
                                          Token::NEWLINE, Token::ENDMARKER}));
        EXPECT_EQ(
            tv.source_offsets,
            (std::vector<uint32_t>{0, adjacent_offset, adjacent_offset + 3,
                                   adjacent_offset + 4}));
        EXPECT_EQ(string_for_string_token(input, 0), literal);
        EXPECT_EQ(input.get_line_column(adjacent_offset), (std::pair{2u, 5u}));
    }
}

TEST(Tokenizer, comment_issue)
{
    test::VmTestContext context;
    std::wstring source =
        L""
        "# Program to display the Fibonacci sequence up to n-th term\n"
        "\n"
        "nterms = int(input(\"How many terms? \"))\n"
        "\n"
        "# first two terms\n"
        "n1, n2 = 0, 1\n"
        "count = 0\n"
        "\n";
    ;
    CompilationUnit input(source);
    std::vector<Token> expected_tokens = {
        Token::NEWLINE, Token::NAME,       Token::EQUAL,   Token::NAME,
        Token::LPAR,    Token::NAME,       Token::LPAR,    Token::STRING,
        Token::RPAR,    Token::RPAR,       Token::NEWLINE, Token::NAME,
        Token::COMMA,   Token::NAME,       Token::EQUAL,   Token::INT_NUMBER,
        Token::COMMA,   Token::INT_NUMBER, Token::NEWLINE, Token::NAME,
        Token::EQUAL,   Token::INT_NUMBER, Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, leading_comment_and_blank_lines_collapse_to_one_newline)
{
    test::VmTestContext context;
    CompilationUnit input(L"# first comment\n"
                          L"\n"
                          L"   # second comment\n"
                          L"value = 1\n");
    std::vector<Token> expected_tokens = {Token::NEWLINE, Token::NAME,
                                          Token::EQUAL,   Token::INT_NUMBER,
                                          Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, interior_comment_and_blank_lines_collapse_to_one_newline)
{
    test::VmTestContext context;
    CompilationUnit input(L"a = 1\n"
                          L"# comment between statements\n"
                          L"\n"
                          L"  # indented comment between statements\n"
                          L"b = 2\n");
    std::vector<Token> expected_tokens = {
        Token::NAME,       Token::EQUAL,   Token::INT_NUMBER,
        Token::NEWLINE,    Token::NAME,    Token::EQUAL,
        Token::INT_NUMBER, Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, blank_line_inside_block_emits_newline_without_indent_changes)
{
    test::VmTestContext context;
    CompilationUnit input(L"if True:\n"
                          L"    a = 1\n"
                          L"\n"
                          L"    # comment-only line in block\n"
                          L"    b = 2\n");
    std::vector<Token> expected_tokens = {
        Token::IF,      Token::TRUE,   Token::COLON,    Token::NEWLINE,
        Token::INDENT,  Token::NAME,   Token::EQUAL,    Token::INT_NUMBER,
        Token::NEWLINE, Token::NAME,   Token::EQUAL,    Token::INT_NUMBER,
        Token::NEWLINE, Token::DEDENT, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, newlines_inside_brackets_do_not_emit_newline_or_indent_tokens)
{
    test::VmTestContext context;
    CompilationUnit input(L"value = f(\n"
                          L"    [1,\n"
                          L"     2],\n"
                          L"    {3: 4}\n"
                          L")\n");
    std::vector<Token> expected_tokens = {
        Token::NAME,    Token::EQUAL,      Token::NAME,   Token::LPAR,
        Token::LSQB,    Token::INT_NUMBER, Token::COMMA,  Token::INT_NUMBER,
        Token::RSQB,    Token::COMMA,      Token::LBRACE, Token::INT_NUMBER,
        Token::COLON,   Token::INT_NUMBER, Token::RBRACE, Token::RPAR,
        Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, ellipsis_token)
{
    test::VmTestContext context;
    CompilationUnit input(L"...\n");
    std::vector<Token> expected_tokens = {Token::ELLIPSIS, Token::NEWLINE,
                                          Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, comments_inside_brackets_do_not_end_statement)
{
    test::VmTestContext context;
    CompilationUnit input(L"value = (\n"
                          L"    1,  # first\n"
                          L"    2\n"
                          L")\n");
    std::vector<Token> expected_tokens = {
        Token::NAME,       Token::EQUAL,   Token::LPAR,
        Token::INT_NUMBER, Token::COMMA,   Token::INT_NUMBER,
        Token::RPAR,       Token::NEWLINE, Token::ENDMARKER};

    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens, expected_tokens);
}

TEST(Tokenizer, explicit_line_joins_preserve_physical_token_offsets)
{
    test::VmTestContext context;
    for(std::wstring_view newline: {L"\n", L"\r\n", L"\r"})
    {
        std::wstring source = L"x = 1 + \\";
        source += newline;
        const uint32_t operand_offset = source.size() + 2;
        source += L"  2";
        const uint32_t newline_offset = source.size();
        source += newline;
        CompilationUnit input(source);
        TokenVector tv = tokenize(context.thread(), input).value();

        EXPECT_EQ(tv.tokens,
                  (std::vector{Token::NAME, Token::EQUAL, Token::INT_NUMBER,
                               Token::PLUS, Token::INT_NUMBER, Token::NEWLINE,
                               Token::ENDMARKER}));
        EXPECT_EQ(
            tv.source_offsets,
            (std::vector<uint32_t>{0, 2, 4, 6, operand_offset, newline_offset,
                                   uint32_t(source.size())}));
        EXPECT_EQ(input.get_line_column(operand_offset), (std::pair{2u, 3u}));
    }
}

TEST(Tokenizer, explicit_line_joins_before_code_preserve_indentation)
{
    test::VmTestContext context;
    CompilationUnit input(L"if True:\n"
                          L"    \\\n"  // Joined blank line.
                          L"\n"
                          L"    \\\n"
                          L"  \\\n"
                          L"x = 1\n"
                          L"y = 2\n");
    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens,
              (std::vector{Token::IF, Token::TRUE, Token::COLON, Token::NEWLINE,
                           Token::INDENT, Token::NAME, Token::EQUAL,
                           Token::INT_NUMBER, Token::NEWLINE, Token::DEDENT,
                           Token::NAME, Token::EQUAL, Token::INT_NUMBER,
                           Token::NEWLINE, Token::ENDMARKER}));
}

TEST(Tokenizer, explicit_line_joins_keep_token_and_comment_boundaries)
{
    test::VmTestContext context;
    CompilationUnit input(L"(first\\\n"
                          L"second)  # comment \\\n"
                          L"third \\\n"
                          L"\n"
                          L"fourth\n");
    TokenVector tv = tokenize(context.thread(), input).value();
    EXPECT_EQ(tv.tokens,
              (std::vector{Token::LPAR, Token::NAME, Token::NAME, Token::RPAR,
                           Token::NEWLINE, Token::NAME, Token::NEWLINE,
                           Token::NAME, Token::NEWLINE, Token::ENDMARKER}));
}

TEST(Tokenizer, explicit_line_join_errors_point_after_the_backslash)
{
    test::VmTestContext context;
    struct Case
    {
        const wchar_t *source;
        Token error;
        uint32_t offset;
    };
    for(const Case &test: {
            Case{L"x = 1 \\ \n2", Token::ERRORTOKEN_INVALID_LINE_JOIN, 7},
            Case{L"x = 1 \\\t\n2", Token::ERRORTOKEN_INVALID_LINE_JOIN, 7},
            Case{L"\\# comment\n2", Token::ERRORTOKEN_INVALID_LINE_JOIN, 1},
            Case{L"x = 1 \\", Token::ERRORTOKEN_LINE_JOIN_EOF, 7},
            Case{L"x = 1 \\\n", Token::ERRORTOKEN_LINE_JOIN_EOF, 7},
            Case{L"\\\r\n", Token::ERRORTOKEN_LINE_JOIN_EOF, 1},
        })
    {
        SCOPED_TRACE(test.source);
        CompilationUnit input(test.source);
        TokenVector tv = tokenize(context.thread(), input).value();
        ASSERT_GE(tv.size(), 3u);
        const size_t error_index = tv.size() - 3;
        EXPECT_EQ(tv.tokens[error_index], test.error);
        EXPECT_EQ(tv.source_offsets[error_index], test.offset);
    }
}

TEST(Tokenizer, bad_indentation)
{
    expect_tokenize_error(L"if True:\n"
                          L"    a = 1\n"
                          L"  b = 2\n",
                          L"IndentationError",
                          L"unindent does not match any outer "
                          L"indentation level 2");
}
