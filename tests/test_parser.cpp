#include "builtin_types/bytes.h"
#include "builtin_types/float.h"
#include "builtin_types/str.h"
#include "builtin_types/unicode.h"
#include "compiler/ast_print.h"
#include "compiler/codegen.h"
#include "compiler/compilation_unit.h"
#include "compiler/parser.h"
#include "compiler/token_print.h"
#include "compiler/tokenizer.h"
#include "runtime/virtual_machine.h"
#include "test_helpers.h"
#include <fmt/xchar.h>
#include <gtest/gtest.h>

using namespace cl;

static std::string parse(const wchar_t *in_str)
{
    test::ParsedFile parsed(in_str);
    std::string actual = fmt::to_string(parsed.ast);
    return actual;
}

static std::string parse_with_start_rule(
    const wchar_t *in_str, StartRule start_rule,
    CompileContinuationInfo *compile_continuation_info = nullptr)
{
    VirtualMachine vm;
    ThreadState::ActivationScope active_thread(vm.get_default_thread());
    CompilationUnit compilation_unit(in_str);
    TokenVector tokens(
        tokenize(vm.get_default_thread(), compilation_unit).value());
    AstVector ast = cl::parse(vm.get_default_thread(), tokens, start_rule,
                              compile_continuation_info)
                        .value();
    return fmt::to_string(ast);
}

static Expected<AstVector> parse_ast_with_start_rule(
    const wchar_t *in_str, StartRule start_rule,
    CompileContinuationInfo *compile_continuation_info = nullptr)
{
    VirtualMachine vm;
    ThreadState::ActivationScope active_thread(vm.get_default_thread());
    CompilationUnit compilation_unit(in_str);
    TokenVector tokens(
        tokenize(vm.get_default_thread(), compilation_unit).value());
    return cl::parse(vm.get_default_thread(), tokens, start_rule,
                     compile_continuation_info);
}

static void expect_parse_error(const wchar_t *source,
                               const char *expected_message)
{
    VirtualMachine vm;
    ThreadState::ActivationScope active_thread(vm.get_default_thread());
    CompilationUnit compilation_unit(source);
    TokenVector tokens(
        tokenize(vm.get_default_thread(), compilation_unit).value());
    Expected<AstVector> ast =
        cl::parse(vm.get_default_thread(), tokens, StartRule::File);
    EXPECT_TRUE(ast.has_exception());
    ASSERT_EQ(PendingExceptionKind::Object,
              vm.get_default_thread()->pending_exception_kind());
    TValue<Exception> exception =
        vm.get_default_thread()->pending_exception_object();
    std::wstring actual = string_as_wchar_t(
        exception.extract()->get_shape()->get_class()->get_name());
    actual += L": ";
    actual += string_as_wchar_t(cl::test::native_exception_message(exception));
    std::string expected(expected_message);
    if(expected.rfind("SyntaxError: ", 0) == 0 ||
       expected.rfind("IndentationError: ", 0) == 0 ||
       expected.rfind("SystemError: ", 0) == 0)
    {
        EXPECT_EQ(expected, unicode::encode_utf8(actual));
    }
    else
    {
        EXPECT_EQ(expected,
                  unicode::encode_utf8(string_as_wchar_t(
                      cl::test::native_exception_message(exception))));
    }
}

TEST(Parser, simple)
{
    std::string expected = "1 + 2 * (4 + 3)\n";
    std::string actual = parse(L"1 + 2  *  (4 + 3)");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, empty_file)
{
    std::string actual = parse(L"");

    EXPECT_EQ("", actual);
}

TEST(Parser, simple2)
{
    std::string expected = "(1 << 4) + 3\n";
    std::string actual = parse(L"(1 << 4) + 3");
    EXPECT_EQ(expected, actual);
}

TEST(Parser, interactive_expression)
{
    std::string expected = "1 + 2\n";
    std::string actual =
        parse_with_start_rule(L"1 + 2\n", StartRule::Interactive);
    EXPECT_EQ(expected, actual);
}

TEST(Parser, interactive_statement)
{
    std::string expected = "a = 4\n";
    std::string actual =
        parse_with_start_rule(L"a = 4\n", StartRule::Interactive);
    EXPECT_EQ(expected, actual);
}

TEST(Parser, decorated_function_renders_decorators_in_source_order)
{
    EXPECT_EQ("class C:\n"
              "    @d.attr\n"
              "    @(alias := factory(1, 2))\n"
              "    def f():\n"
              "        pass\n",
              parse(L"class C:\n"
                    L"    @d.attr\n"
                    L"    # Between decorators\n"
                    L"    @alias := factory(\n"
                    L"        1, 2)\n"
                    L"    def f(): pass\n"));
}

TEST(Parser, decorated_class_renders_decorators_in_source_order)
{
    EXPECT_EQ("@register\n"
              "@configure(42)\n"
              "class C(Base):\n"
              "    pass\n",
              parse_with_start_rule(L"@register\n"
                                    L"@configure(42)\n"
                                    L"class C(Base): pass\n",
                                    StartRule::Interactive));
}

TEST(Parser, decorator_prefix_requires_a_function_or_class_definition)
{
    for(const wchar_t *source:
        {L"@d\n", L"@d, e\ndef f(): pass\n", L"@d\nvalue = 42\n",
         L"@d\nasync def f(): pass\n"})
    {
        CompileContinuationInfo continuation;
        EXPECT_TRUE(
            parse_ast_with_start_rule(source, StartRule::File, &continuation)
                .has_exception());
        EXPECT_FALSE(continuation.incomplete_input);
    }
}

TEST(Parser, decorator_prefix_reports_current_interactive_indentation)
{
    CompileContinuationInfo continuation;
    EXPECT_TRUE(parse_ast_with_start_rule(L"@d\n@e\n", StartRule::Interactive,
                                          &continuation)
                    .has_exception());
    EXPECT_TRUE(continuation.incomplete_input);
    EXPECT_EQ(0u, continuation.next_indentation_level);

    EXPECT_TRUE(parse_ast_with_start_rule(L"if True:\n    @d\n",
                                          StartRule::Interactive, &continuation)
                    .has_exception());
    EXPECT_TRUE(continuation.incomplete_input);
    EXPECT_EQ(1u, continuation.next_indentation_level);
}

TEST(Parser, incomplete_interactive_suite_reports_next_indentation_level)
{
    CompileContinuationInfo compile_continuation_info;
    Expected<AstVector> ast = parse_ast_with_start_rule(
        L"if True:\n", StartRule::Interactive, &compile_continuation_info);
    EXPECT_TRUE(ast.has_exception());
    EXPECT_TRUE(compile_continuation_info.incomplete_input);
    EXPECT_EQ(1u, compile_continuation_info.next_indentation_level);
}

TEST(Parser, nested_incomplete_interactive_suite_reports_next_indentation_level)
{
    CompileContinuationInfo compile_continuation_info;
    Expected<AstVector> ast = parse_ast_with_start_rule(
        L"if True:\n"
        L"    if True:\n",
        StartRule::Interactive, &compile_continuation_info);
    EXPECT_TRUE(ast.has_exception());
    EXPECT_TRUE(compile_continuation_info.incomplete_input);
    EXPECT_EQ(2u, compile_continuation_info.next_indentation_level);
}

TEST(Parser, compile_in_module_reports_compile_continuation_info)
{
    for(const wchar_t *source:
        {L"if True:\n", L"def f(a, a):\n", L"def f(__debug__):\n"})
    {
        test::VmTestContext test_context;
        ThreadState::ActivationScope activation_scope(test_context.thread());
        TValue<String> module_name =
            test_context.vm().get_or_create_interned_string_value(L"<test>");
        ModuleObject *module = test_context.make_test_module_object(
            module_name,
            test_context.vm().global_builtins_module().raw_value());
        CompileContinuationInfo compile_continuation_info;

        Expected<CodeObject *> code = test_context.thread()->compile_in_module(
            source, StartRule::Interactive, module,
            LanguageMode::StandardsCompliant, &compile_continuation_info);
        EXPECT_TRUE(code.has_exception());
        EXPECT_TRUE(compile_continuation_info.incomplete_input);
        EXPECT_EQ(1u, compile_continuation_info.next_indentation_level);
    }
}

TEST(Parser, invalid_parameter_names_are_a_compilation_check)
{
    for(const wchar_t *source:
        {L"def f(a, a): pass\n", L"def f(__debug__): pass\n"})
    {
        EXPECT_TRUE(
            parse_ast_with_start_rule(source, StartRule::File).has_value());
    }
}

TEST(Parser, unterminated_single_string_is_not_incomplete_input)
{
    CompileContinuationInfo compile_continuation_info;
    Expected<AstVector> ast = parse_ast_with_start_rule(
        L"x = \"abc\n", StartRule::Interactive, &compile_continuation_info);
    EXPECT_TRUE(ast.has_exception());
    EXPECT_FALSE(compile_continuation_info.incomplete_input);
}

TEST(Parser, short_string_line_join_at_eof_continues_in_interactive_mode)
{
    for(std::wstring_view newline: {L"\n", L"\r\n", L"\r"})
    {
        std::wstring source = L"if True:\n    x = rb'a\\";
        source += newline;

        CompileContinuationInfo interactive;
        EXPECT_TRUE(parse_ast_with_start_rule(
                        source.c_str(), StartRule::Interactive, &interactive)
                        .has_exception());
        EXPECT_TRUE(interactive.incomplete_input);
        EXPECT_EQ(1u, interactive.next_indentation_level);

        CompileContinuationInfo file;
        EXPECT_TRUE(
            parse_ast_with_start_rule(source.c_str(), StartRule::File, &file)
                .has_exception());
        EXPECT_FALSE(file.incomplete_input);
    }
}

TEST(Parser, short_string_unescaped_newline_stops_continuation)
{
    for(const wchar_t *source:
        {L"x = 'a\\\\\n", L"x = 'a\\\nb\n", L"x = 'a\\\n\n"})
    {
        CompileContinuationInfo continuation;
        EXPECT_TRUE(parse_ast_with_start_rule(source, StartRule::Interactive,
                                              &continuation)
                        .has_exception());
        EXPECT_FALSE(continuation.incomplete_input);
    }
}

TEST(Parser, invalid_number_suffixes_fail_without_requesting_continuation)
{
    const struct
    {
        const wchar_t *source;
        std::wstring_view diagnostic;
    } cases[] = {
        {L"1ub'''a\n", L"invalid decimal literal"},
        {L"1r'''a\n", L"invalid decimal literal"},
        {L"1foo\n", L"invalid decimal literal"},
        {L"1iffoo\n", L"invalid decimal literal"},
        {L"1_\n", L"invalid decimal literal"},
        {L"1.r'''a\n", L"invalid decimal literal"},
        {L".5r'''a\n", L"invalid decimal literal"},
        {L"1e+2r'''a\n", L"invalid decimal literal"},
        {L"1e+\n", L"invalid decimal literal"},
        {L"(1r'''a\n", L"invalid decimal literal"},
        {L"0xAr'''a\n", L"invalid hexadecimal literal"},
        {L"0o7r'''a\n", L"invalid octal literal"},
        {L"0b1r'''a\n", L"invalid binary literal"},
    };

    VirtualMachine vm;
    ThreadState *thread = vm.get_default_thread();
    ThreadState::ActivationScope active_thread(thread);
    for(const auto &test_case: cases)
    {
        SCOPED_TRACE(unicode::encode_utf8(test_case.source));
        CompilationUnit compilation_unit(test_case.source);
        TokenVector tokens(tokenize(thread, compilation_unit).value());
        for(StartRule start_rule: {StartRule::File, StartRule::Interactive})
        {
            SCOPED_TRACE(static_cast<int>(start_rule));
            CompileContinuationInfo continuation;
            ASSERT_TRUE(cl::parse(thread, tokens, start_rule, &continuation)
                            .has_exception());
            EXPECT_FALSE(continuation.incomplete_input);
            ASSERT_EQ(thread->pending_exception_kind(),
                      PendingExceptionKind::Object);
            TValue<Exception> exception = thread->pending_exception_object();
            EXPECT_EQ(
                string_as_wchar_t(
                    exception.extract()->get_shape()->get_class()->get_name()),
                std::wstring_view(L"SyntaxError"));
            std::wstring_view message = string_as_wchar_t(
                cl::test::native_exception_message(exception));
            EXPECT_TRUE(message.starts_with(test_case.diagnostic));
            thread->clear_pending_exception();
        }
    }
}

TEST(Parser, numbers_can_be_immediately_followed_by_expression_keywords)
{
    for(const wchar_t *source:
        {L"1and 2\n", L".5if True else 2\n", L"1not in []\n"})
    {
        SCOPED_TRACE(unicode::encode_utf8(source));
        EXPECT_TRUE(
            parse_ast_with_start_rule(source, StartRule::File).has_value());
    }
}

TEST(Parser, incompatible_string_prefixes_fail_without_requesting_continuation)
{
    expect_parse_error(
        L"Ru'abc'\n",
        "SyntaxError: 'u' and 'r' prefixes are incompatible at offset 0 "
        "(line 1, column 1), near \"Ru'abc'\"");

    const struct
    {
        std::wstring_view prefixes[2];
        std::wstring_view diagnostic;
    } cases[] = {
        {{L"ub", L"Bu"}, L"'u' and 'b' prefixes are incompatible"},
        {{L"ur", L"Ru"}, L"'u' and 'r' prefixes are incompatible"},
        {{L"uf", L"Fu"}, L"'u' and 'f' prefixes are incompatible"},
        {{L"ut", L"Tu"}, L"'u' and 't' prefixes are incompatible"},
        {{L"bf", L"Fb"}, L"'b' and 'f' prefixes are incompatible"},
        {{L"bt", L"Tb"}, L"'b' and 't' prefixes are incompatible"},
        {{L"ft", L"Tf"}, L"'f' and 't' prefixes are incompatible"},
        {{L"rBu", L"bftru"}, L"'u' and 'b' prefixes are incompatible"},
        {{L"ufr", L"rfU"}, L"'u' and 'r' prefixes are incompatible"},
    };

    VirtualMachine vm;
    ThreadState *thread = vm.get_default_thread();
    ThreadState::ActivationScope active_thread(thread);
    for(const auto &test_case: cases)
    {
        for(std::wstring_view prefix: test_case.prefixes)
        {
            for(const std::wstring &source:
                {std::wstring(prefix) + L"'text'\n",
                 std::wstring(prefix) + L"\"\"\"complete\"\"\"\n",
                 L"'adjacent' " + std::wstring(prefix) + L"'''unfinished\n",
                 std::wstring(prefix) + L"'unfinished\n",
                 std::wstring(prefix) + L"'joined\\\n"})
            {
                SCOPED_TRACE(unicode::encode_utf8(source));
                CompilationUnit compilation_unit(source.c_str());
                TokenVector tokens(tokenize(thread, compilation_unit).value());
                for(StartRule start_rule:
                    {StartRule::File, StartRule::Interactive})
                {
                    SCOPED_TRACE(static_cast<int>(start_rule));
                    CompileContinuationInfo continuation;
                    ASSERT_TRUE(
                        cl::parse(thread, tokens, start_rule, &continuation)
                            .has_exception());
                    EXPECT_FALSE(continuation.incomplete_input);
                    ASSERT_EQ(thread->pending_exception_kind(),
                              PendingExceptionKind::Object);
                    TValue<Exception> exception =
                        thread->pending_exception_object();
                    std::wstring_view message = string_as_wchar_t(
                        cl::test::native_exception_message(exception));
                    EXPECT_TRUE(message.starts_with(test_case.diagnostic));
                    thread->clear_pending_exception();
                }
            }
        }
    }
}

TEST(Parser, string_prefix_check_preserves_identifiers_and_valid_literals)
{
    for(const wchar_t *source:
        {L"ub = 1\n", L"rBu = 1\n", L"ubx = 1\n", L"uUB = 1\n", L"\"text\"\n",
         L"u'text'\n", L"r'text'\n", L"b'text'\n", L"rb'text'\n",
         L"bR'text'\n"})
    {
        EXPECT_TRUE(
            parse_ast_with_start_rule(source, StartRule::File).has_value());
    }

    for(const wchar_t *source:
        {L"ubx'''unfinished\n", L"uUB'''unfinished\n", L"ub '''unfinished\n",
         L"rb'''unfinished\n", L"rf'''unfinished\n", L"tr'''unfinished\n"})
    {
        CompileContinuationInfo continuation;
        EXPECT_TRUE(parse_ast_with_start_rule(source, StartRule::Interactive,
                                              &continuation)
                        .has_exception());
        EXPECT_TRUE(continuation.incomplete_input);
    }
}

TEST(Parser, invalid_character_reports_code_point)
{
    expect_parse_error(L"\u2764\ufe0f\n",
                       "SyntaxError: invalid character '❤' (U+2764) at "
                       "offset 0 (line 1, column 1), near \"❤️\"");
}

TEST(Parser, unterminated_triple_string_reports_current_indentation_level)
{
    CompileContinuationInfo compile_continuation_info;
    Expected<AstVector> ast = parse_ast_with_start_rule(
        L"x = \"\"\"abc\n", StartRule::Interactive, &compile_continuation_info);
    EXPECT_TRUE(ast.has_exception());
    EXPECT_TRUE(compile_continuation_info.incomplete_input);
    EXPECT_EQ(0u, compile_continuation_info.next_indentation_level);
}

TEST(Parser, open_bracket_at_eof_reports_current_indentation_level)
{
    CompileContinuationInfo compile_continuation_info;
    Expected<AstVector> ast = parse_ast_with_start_rule(
        L"x = (1 +\n", StartRule::Interactive, &compile_continuation_info);
    EXPECT_TRUE(ast.has_exception());
    EXPECT_TRUE(compile_continuation_info.incomplete_input);
    EXPECT_EQ(0u, compile_continuation_info.next_indentation_level);
}

TEST(Parser, open_bracket_inside_suite_reports_current_indentation_level)
{
    CompileContinuationInfo compile_continuation_info;
    Expected<AstVector> ast = parse_ast_with_start_rule(
        L"if True:\n"
        L"    x = (1 +\n",
        StartRule::Interactive, &compile_continuation_info);
    EXPECT_TRUE(ast.has_exception());
    EXPECT_TRUE(compile_continuation_info.incomplete_input);
    EXPECT_EQ(1u, compile_continuation_info.next_indentation_level);
}

TEST(Parser, line_join_at_eof_reports_current_indentation_level)
{
    for(StartRule rule: {StartRule::Interactive, StartRule::File})
    {
        CompileContinuationInfo continuation;
        EXPECT_TRUE(
            parse_ast_with_start_rule(L"x = 1 + \\\n", rule, &continuation)
                .has_exception());
        EXPECT_TRUE(continuation.incomplete_input);
        EXPECT_EQ(0u, continuation.next_indentation_level);

        EXPECT_TRUE(parse_ast_with_start_rule(L"if True:\n"
                                              L"    x = 1 + \\\n",
                                              rule, &continuation)
                        .has_exception());
        EXPECT_TRUE(continuation.incomplete_input);
        EXPECT_EQ(1u, continuation.next_indentation_level);
    }
}

TEST(Parser, interactive_joins_preserve_indentation_during_lookahead)
{
    for(const wchar_t *prefix:
        {L"print(1 not", L"print(1, 2, sep=':',", L"print(1, 2, sep=':', end",
         L"print(**{}, end", L"def f(x, /", L"def f(**kw,", L"def f(x=1, y",
         L"def f(x=1, y: int", L"(lambda x, /", L"(lambda **kw,",
         L"(lambda x=1, y"})
    {
        SCOPED_TRACE(prefix);
        for(const wchar_t *ending: {L"\\\n", L"\n"})
        {
            std::wstring source =
                std::wstring(L"if True:\n    ") + prefix + ending;
            CompileContinuationInfo continuation;
            EXPECT_TRUE(parse_ast_with_start_rule(source.c_str(),
                                                  StartRule::Interactive,
                                                  &continuation)
                            .has_exception());
            EXPECT_TRUE(continuation.incomplete_input);
            EXPECT_EQ(1u, continuation.next_indentation_level);
        }
    }
}

TEST(Parser, interactive_target_joins_preserve_indentation)
{
    for(const wchar_t *prefix: {L"del (x or [])", L"with io.StringIO() as [1]"})
    {
        SCOPED_TRACE(prefix);
        std::wstring source = std::wstring(prefix) + L"\\\n";
        CompileContinuationInfo continuation;
        EXPECT_TRUE(parse_ast_with_start_rule(
                        source.c_str(), StartRule::Interactive, &continuation)
                        .has_exception());
        EXPECT_TRUE(continuation.incomplete_input);
        EXPECT_EQ(0u, continuation.next_indentation_level);

        source = L"if True:\n    " + source;
        EXPECT_TRUE(parse_ast_with_start_rule(
                        source.c_str(), StartRule::Interactive, &continuation)
                        .has_exception());
        EXPECT_TRUE(continuation.incomplete_input);
        EXPECT_EQ(1u, continuation.next_indentation_level);
    }
}

TEST(Parser, interactive_target_joins_validate_completed_targets)
{
    for(const wchar_t *source: {L"del (x or [])\\\n[0]\n",
                                L"with io.StringIO() as [1]\\\n[0]: pass\n"})
    {
        SCOPED_TRACE(source);
        EXPECT_FALSE(parse_ast_with_start_rule(source, StartRule::Interactive)
                         .has_exception());
    }
    for(const wchar_t *source:
        {L"del (x or [])\\#bad\n", L"with io.StringIO() as [1]\\#bad\n",
         L"del (x or [])\\\n\n", L"with io.StringIO() as [1]\\\n: pass\n"})
    {
        SCOPED_TRACE(source);
        CompileContinuationInfo continuation;
        EXPECT_TRUE(parse_ast_with_start_rule(source, StartRule::Interactive,
                                              &continuation)
                        .has_exception());
        EXPECT_FALSE(continuation.incomplete_input);
    }
}

TEST(Parser, interactive_comparison_and_keyword_errors_are_final)
{
    for(const wchar_t *source:
        {L"f(1 not \\#bad\n", L"f(x=1, \\#bad\n", L"f(x=1, y\\#bad\n",
         L"f(1 not 2)\n", L"f(x=1, y)\n", L"f(x=1, 42)\n"})
    {
        SCOPED_TRACE(source);
        CompileContinuationInfo continuation;
        EXPECT_TRUE(parse_ast_with_start_rule(source, StartRule::Interactive,
                                              &continuation)
                        .has_exception());
        EXPECT_FALSE(continuation.incomplete_input);
    }
}

TEST(Parser, malformed_line_join_is_a_hard_syntax_error)
{
    for(const wchar_t *source: {L"x = 1 + \\ \n", L"x = 1 + \\# comment\n"})
    {
        CompileContinuationInfo continuation;
        EXPECT_TRUE(parse_ast_with_start_rule(source, StartRule::Interactive,
                                              &continuation)
                        .has_exception());
        EXPECT_FALSE(continuation.incomplete_input);
    }
}

TEST(Parser, if_stmt)
{
    std::string expected = ("if a < b:\n"
                            "    return b\n"
                            "else:\n"
                            "    return a\n");
    std::string actual = parse(L""
                               "if a < b:\n"
                               "    return b\n"
                               "else:\n"
                               "    return a\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, if_elif_else_stmt)
{
    std::string expected = ("if a:\n"
                            "    return 1\n"
                            "elif b:\n"
                            "    return 2\n"
                            "else:\n"
                            "    return 3\n");
    std::string actual = parse(L""
                               "if a:\n"
                               "    return 1\n"
                               "elif b:\n"
                               "    return 2\n"
                               "else:\n"
                               "    return 3\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, while_else_stmt)
{
    std::string expected = ("while a:\n"
                            "    a -= 1\n"
                            "else:\n"
                            "    return a\n");
    std::string actual = parse(L""
                               "while a:\n"
                               "    a -= 1\n"
                               "else:\n"
                               "    return a\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, raise_stmt)
{
    std::string expected = "raise ValueError\n";
    std::string actual = parse(L"raise ValueError\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, bare_raise_stmt)
{
    std::string expected = "raise\n";
    std::string actual = parse(L"raise\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, with_stmt)
{
    std::string expected = ("with manager() as value:\n"
                            "    use(value)\n");
    std::string actual = parse(L"with manager() as value:\n"
                               "    use(value)\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, with_multiple_items_stmt)
{
    std::string expected = ("with first() as a, second() as b:\n"
                            "    use(a, b)\n");
    std::string actual = parse(L"with first() as a, second() as b:\n"
                               "    use(a, b)\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, with_stmt_rejects_trailing_comma)
{
    expect_parse_error(L"with manager(), :\n"
                       L"    pass\n",
                       "SyntaxError: Unexpected token COLON at offset 16 "
                       "(line 1, column 17), near \"with manager(), :\"");
}

TEST(Parser, try_bare_except_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "except:\n"
                            "    recovered()\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "except:\n"
                               "    recovered()\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, try_typed_except_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "except NameError:\n"
                            "    recovered()\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "except NameError:\n"
                               "    recovered()\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, try_typed_except_as_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "except NameError as e:\n"
                            "    recovered(e)\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "except NameError as e:\n"
                               "    recovered(e)\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, try_multiple_except_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "except ValueError:\n"
                            "    value_recovered()\n"
                            "except NameError:\n"
                            "    name_recovered()\n"
                            "except:\n"
                            "    fallback()\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "except ValueError:\n"
                               "    value_recovered()\n"
                               "except NameError:\n"
                               "    name_recovered()\n"
                               "except:\n"
                               "    fallback()\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, try_statement_separates_handlers_and_unwraps_trailing_blocks)
{
    test::ParsedFile parsed(LR"(try:
    risky()
except ValueError as error:
    report(error)
except TypeError:
    retry()
except:
    raise
else:
    success()
finally:
    cleanup()
)");
    const auto &ast = parsed.ast;
    int32_t idx = ast.children[ast.root_node].front();
    const auto &nodes = ast.children[idx];
    ASSERT_EQ(6u, nodes.size());
    const auto statement = ast.try_statement(idx);
    EXPECT_EQ(nodes[0], statement.body);
    ASSERT_EQ(3u, statement.handlers.size());
    EXPECT_EQ(nodes.data() + 1, statement.handlers.data());
    EXPECT_EQ(ast.children[nodes[4]].front(), statement.else_body);
    EXPECT_EQ(ast.children[nodes[5]].front(), statement.finally_body);

    const auto named = ast.except_handler(statement.handlers[0]);
    EXPECT_EQ(ast.children[nodes[1]][0], named.type);
    EXPECT_EQ(ast.children[nodes[1]][1], named.name);
    EXPECT_EQ(ast.children[nodes[1]][2], named.body);

    const auto typed = ast.except_handler(statement.handlers[1]);
    EXPECT_EQ(ast.children[nodes[2]][0], typed.type);
    EXPECT_EQ(-1, typed.name);
    EXPECT_EQ(ast.children[nodes[2]][1], typed.body);

    const auto bare = ast.except_handler(statement.handlers[2]);
    EXPECT_EQ(-1, bare.type);
    EXPECT_EQ(-1, bare.name);
    EXPECT_EQ(ast.children[nodes[3]][0], bare.body);
}

TEST(Parser, try_finally_has_no_handlers_or_else)
{
    test::ParsedFile parsed(L"try:\n    risky()\nfinally:\n    cleanup()\n");
    const auto &ast = parsed.ast;
    int32_t idx = ast.children[ast.root_node].front();
    const auto statement = ast.try_statement(idx);
    EXPECT_TRUE(statement.handlers.empty());
    EXPECT_EQ(-1, statement.else_body);
    EXPECT_EQ(ast.children[ast.children[idx].back()].front(),
              statement.finally_body);
}

TEST(Parser, try_finally_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "finally:\n"
                            "    cleanup()\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "finally:\n"
                               "    cleanup()\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, try_except_finally_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "except NameError:\n"
                            "    recovered()\n"
                            "finally:\n"
                            "    cleanup()\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "except NameError:\n"
                               "    recovered()\n"
                               "finally:\n"
                               "    cleanup()\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, try_except_else_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "except NameError:\n"
                            "    recovered()\n"
                            "else:\n"
                            "    succeeded()\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "except NameError:\n"
                               "    recovered()\n"
                               "else:\n"
                               "    succeeded()\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, try_except_else_finally_stmt)
{
    std::string expected = ("try:\n"
                            "    risky()\n"
                            "except NameError:\n"
                            "    recovered()\n"
                            "else:\n"
                            "    succeeded()\n"
                            "finally:\n"
                            "    cleanup()\n");
    std::string actual = parse(L"try:\n"
                               "    risky()\n"
                               "except NameError:\n"
                               "    recovered()\n"
                               "else:\n"
                               "    succeeded()\n"
                               "finally:\n"
                               "    cleanup()\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, for_stmt)
{
    std::string expected = ("for x in y:\n"
                            "    x\n");
    std::string actual = parse(L""
                               "for x in y:\n"
                               "    x\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, for_else_stmt)
{
    std::string expected = ("for x in range(3):\n"
                            "    x\n"
                            "else:\n"
                            "    return 1\n");
    std::string actual = parse(L""
                               "for x in range(3):\n"
                               "    x\n"
                               "else:\n"
                               "    return 1\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, global_stmt)
{
    std::string expected = "global a, b\n";
    std::string actual = parse(L"global a, b\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, string_literal_stores_constant_value)
{
    test::ParsedFile parsed(L"\"abc\"\n");

    EXPECT_TRUE(parsed.ast.kinds[parsed.ast.root_node].node_kind ==
                AstNodeKind::STATEMENT_SEQUENCE);

    int32_t stmt_idx = parsed.ast.children[parsed.ast.root_node][0];
    EXPECT_TRUE(parsed.ast.kinds[stmt_idx].node_kind ==
                AstNodeKind::STATEMENT_EXPRESSION);

    int32_t literal_idx = parsed.ast.children[stmt_idx][0];
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].node_kind ==
                AstNodeKind::EXPRESSION_LITERAL);
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].operator_kind ==
                AstOperatorKind::STRING);
    EXPECT_STREQ(L"abc", string_as_wchar_t(TValue<String>::from_value_assumed(
                             parsed.ast.constants[literal_idx])));
}

TEST(Parser, adjacent_strings_store_one_constant_at_the_first_literal)
{
    test::ParsedFile parsed(L"('a' r'\\n' u'''b''' '')\n");
    const AstVector &ast = parsed.ast;
    ASSERT_EQ(1u, ast.children[ast.root_node].size());
    int32_t stmt_idx = ast.children[ast.root_node][0];
    ASSERT_EQ(1u, ast.children[stmt_idx].size());
    int32_t literal_idx = ast.children[stmt_idx][0];
    ASSERT_TRUE(ast.kinds[literal_idx].node_kind ==
                AstNodeKind::EXPRESSION_LITERAL);
    ASSERT_TRUE(ast.kinds[literal_idx].operator_kind ==
                AstOperatorKind::STRING);
    EXPECT_EQ(1u, ast.source_offsets[literal_idx]);
    EXPECT_EQ(L"a\\nb", string_view(TValue<String>::from_value_assumed(
                            ast.constants[literal_idx])));
}

TEST(Parser, adjacent_literals_reject_mixed_kinds_and_split_escapes)
{
    expect_parse_error(L"('' b'')",
                       "SyntaxError: cannot mix bytes and nonbytes literals");
    expect_parse_error(L"(b'' '')",
                       "SyntaxError: cannot mix bytes and nonbytes literals");
    expect_parse_error(L"('\\x4' '1')",
                       "SyntaxError: Invalid \\x escape in string literal");
    expect_parse_error(L"(b'\\x4' b'1')",
                       "SyntaxError: Invalid \\x escape in bytes literal");
    expect_parse_error(L"('a' b'b' '\\x4')",
                       "SyntaxError: Invalid \\x escape in string literal");
}

TEST(Parser, float_literal_stores_constant_value)
{
    test::ParsedFile parsed(L"1.5\n");

    ASSERT_TRUE(parsed.ast.kinds[parsed.ast.root_node].node_kind ==
                AstNodeKind::STATEMENT_SEQUENCE);

    int32_t stmt_idx = parsed.ast.children[parsed.ast.root_node][0];
    ASSERT_TRUE(parsed.ast.kinds[stmt_idx].node_kind ==
                AstNodeKind::STATEMENT_EXPRESSION);

    int32_t literal_idx = parsed.ast.children[stmt_idx][0];
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].node_kind ==
                AstNodeKind::EXPRESSION_LITERAL);
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].operator_kind ==
                AstOperatorKind::NUMBER);

    Value constant = parsed.ast.constants[literal_idx];
    ASSERT_TRUE(has_native_layout<Float>(constant));
    EXPECT_DOUBLE_EQ(1.5, constant.get_ptr<Float>()->value());
}

TEST(Parser, ellipsis_literal_stores_constant_value)
{
    test::ParsedFile parsed(L"...\n");

    ASSERT_TRUE(parsed.ast.kinds[parsed.ast.root_node].node_kind ==
                AstNodeKind::STATEMENT_SEQUENCE);

    int32_t stmt_idx = parsed.ast.children[parsed.ast.root_node][0];
    ASSERT_TRUE(parsed.ast.kinds[stmt_idx].node_kind ==
                AstNodeKind::STATEMENT_EXPRESSION);

    int32_t literal_idx = parsed.ast.children[stmt_idx][0];
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].node_kind ==
                AstNodeKind::EXPRESSION_LITERAL);
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].operator_kind ==
                AstOperatorKind::ELLIPSIS);
    EXPECT_EQ(Value::Ellipsis(), parsed.ast.constants[literal_idx]);
}

TEST(Parser, string_literal_decodes_escapes_and_prefixes)
{
    test::ParsedFile escaped(L"\"line\\n\\x41\\101\"\n");
    int32_t escaped_stmt = escaped.ast.children[escaped.ast.root_node][0];
    int32_t escaped_literal = escaped.ast.children[escaped_stmt][0];
    EXPECT_STREQ(L"line\nAA",
                 string_as_wchar_t(TValue<String>::from_value_assumed(
                     escaped.ast.constants[escaped_literal])));

    test::ParsedFile raw(L"r\"line\\n\"\n"
                         L"u'\\u263A'\n");
    int32_t raw_stmt = raw.ast.children[raw.ast.root_node][0];
    int32_t raw_literal = raw.ast.children[raw_stmt][0];
    EXPECT_STREQ(L"line\\n",
                 string_as_wchar_t(TValue<String>::from_value_assumed(
                     raw.ast.constants[raw_literal])));

    int32_t unicode_stmt = raw.ast.children[raw.ast.root_node][1];
    int32_t unicode_literal = raw.ast.children[unicode_stmt][0];
    EXPECT_STREQ(L"☺", string_as_wchar_t(TValue<String>::from_value_assumed(
                           raw.ast.constants[unicode_literal])));
}

TEST(Parser, bytes_literal_stores_constant_value)
{
    test::ParsedFile parsed(L"b\"a\\x00\\xff\"\n");

    int32_t stmt_idx = parsed.ast.children[parsed.ast.root_node][0];
    int32_t literal_idx = parsed.ast.children[stmt_idx][0];
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].node_kind ==
                AstNodeKind::EXPRESSION_LITERAL);
    EXPECT_TRUE(parsed.ast.kinds[literal_idx].operator_kind ==
                AstOperatorKind::BYTES);

    TValue<Bytes> bytes =
        TValue<Bytes>::from_value_assumed(parsed.ast.constants[literal_idx]);
    std::span<const uint8_t> view = bytes_view(bytes);
    ASSERT_EQ(size_t(3), view.size());
    EXPECT_EQ(uint8_t('a'), view[0]);
    EXPECT_EQ(uint8_t(0), view[1]);
    EXPECT_EQ(uint8_t(255), view[2]);
}

TEST(Parser, triple_quoted_string_literals_decode_multiline_body)
{
    test::ParsedFile parsed(L"\"\"\"first\n"
                            L"second\\n\"\"\"\n"
                            L"r'''raw\\n\n"
                            L"text'''\n");

    int32_t escaped_stmt = parsed.ast.children[parsed.ast.root_node][0];
    int32_t escaped_literal = parsed.ast.children[escaped_stmt][0];
    EXPECT_STREQ(L"first\nsecond\n",
                 string_as_wchar_t(TValue<String>::from_value_assumed(
                     parsed.ast.constants[escaped_literal])));

    int32_t raw_stmt = parsed.ast.children[parsed.ast.root_node][1];
    int32_t raw_literal = parsed.ast.children[raw_stmt][0];
    EXPECT_STREQ(L"raw\\n\ntext",
                 string_as_wchar_t(TValue<String>::from_value_assumed(
                     parsed.ast.constants[raw_literal])));
}

TEST(Parser, def_stmt)
{
    std::string expected = (""
                            "def maybe_sub(n):\n"
                            "    if n <= 1:\n"
                            "        return n\n"
                            "    return n - 1\n");
    std::string actual = parse(L""
                               "def maybe_sub(n):\n"
                               "    if n <= 1:\n"
                               "        return n\n"
                               "    return n-1\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, rec_call)
{
    std::string expected = (""
                            "def fib(n):\n"
                            "    if n <= 1:\n"
                            "        return n\n"
                            "    return fib(n - 2) + fib(n - 1)\n");
    std::string actual = parse(L""
                               "def fib(n):\n"
                               "    if n <= 1:\n"
                               "        return n\n"
                               "    return fib(n-2) + fib(n-1)\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, calls_accept_trailing_comma)
{
    std::string expected = (""
                            "f(1)\n"
                            "f(1, 2)\n");
    std::string actual = parse(L"f(1,)\n"
                               L"f(1, 2,)\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, calls_accept_newlines_inside_parentheses)
{
    std::string expected = "f(1, 2)\n";
    std::string actual = parse(L"f(\n"
                               L"    1,\n"
                               L"    2,\n"
                               L")\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, calls_accept_keyword_arguments)
{
    std::string expected = "f(1, c=3, b=2)\n";
    std::string actual = parse(L"f(1, c=3, b=2)\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, calls_reject_positional_after_keyword)
{
    expect_parse_error(
        L"f(a=1, 2)\n",
        "SyntaxError: positional argument follows keyword argument");
}

TEST(Parser, calls_reject_repeated_keyword_arguments)
{
    expect_parse_error(L"f(a=1, a=2)\n",
                       "SyntaxError: keyword argument repeated");
}

TEST(Parser, parameters_accept_trailing_comma)
{
    std::string expected = (""
                            "def f(a):\n"
                            "    return a\n"
                            "def g(a, b):\n"
                            "    return a + b\n");
    std::string actual = parse(L"def f(a,):\n"
                               L"    return a\n"
                               L"def g(a, b,):\n"
                               L"    return a + b\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, parameters_accept_defaults)
{
    std::string expected = (""
                            "def f(a=1, b=2):\n"
                            "    return a + b\n");
    std::string actual = parse(L"def f(a=1, b=2):\n"
                               L"    return a + b\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, parameters_accept_varargs)
{
    std::string expected = (""
                            "def f(a, b=1, *args):\n"
                            "    return args\n");
    std::string actual = parse(L"def f(a, b=1, *args):\n"
                               L"    return args\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, parameters_accept_keyword_only)
{
    std::string expected = (""
                            "def f(*args, keyword_only, other=2):\n"
                            "    return keyword_only\n"
                            "def g(a, *, keyword_only):\n"
                            "    return keyword_only\n");
    std::string actual = parse(L"def f(*args, keyword_only, other=2):\n"
                               L"    return keyword_only\n"
                               L"def g(a, *, keyword_only):\n"
                               L"    return keyword_only\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, parameters_accept_positional_only)
{
    std::string expected = (""
                            "def f(a, b, /, c=3):\n"
                            "    return a + c\n"
                            "def g(a, /):\n"
                            "    return a\n");
    std::string actual = parse(L"def f(a, b, /, c=3):\n"
                               L"    return a + c\n"
                               L"def g(a, /):\n"
                               L"    return a\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, parameters_accept_kwargs)
{
    std::string expected = (""
                            "def f(a, *args, keyword_only=1, **kwargs):\n"
                            "    return kwargs\n"
                            "def g(**kwargs):\n"
                            "    return kwargs\n");
    std::string actual = parse(L"def f(a, *args, keyword_only=1, **kwargs):\n"
                               L"    return kwargs\n"
                               L"def g(**kwargs):\n"
                               L"    return kwargs\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, multiple_varargs_parameters_are_not_implemented)
{
    expect_parse_error(L"def f(*args, *rest):\n"
                       L"    return args\n",
                       "SyntaxError: * argument may appear only once");
}

TEST(Parser, parameters_reject_invalid_separators)
{
    expect_parse_error(L"def f(x, / y): pass\n",
                       "SyntaxError: positional-only separator must be "
                       "followed by ',' or ')'");
    expect_parse_error(L"lambda x, / y: x\n",
                       "SyntaxError: positional-only separator must be "
                       "followed by ',' or ':'");
    expect_parse_error(
        L"def f(x=1, y): pass\n",
        "SyntaxError: non-default argument follows default argument");
    expect_parse_error(
        L"def f(/):\n"
        L"    pass\n",
        "SyntaxError: invalid positional-only parameter separator");
    expect_parse_error(L"def f(*):\n"
                       L"    pass\n",
                       "SyntaxError: named arguments must follow bare *");
    expect_parse_error(L"def f(*, **kwargs):\n"
                       L"    pass\n",
                       "SyntaxError: named arguments must follow bare *");
    expect_parse_error(L"def f(**kwargs, after):\n"
                       L"    pass\n",
                       "SyntaxError: arguments cannot follow **kwargs");
}

TEST(Parser, function_and_method_parameter_annotations_parse)
{
    std::string expected = (""
                            "def f(a, b):\n"
                            "    return a + b\n"
                            "class C:\n"
                            "    def method(self, x):\n"
                            "        return x\n");
    std::string actual = parse(L"def f(a: int, b: list[int]) -> str:\n"
                               L"    return a + b\n"
                               L"class C:\n"
                               L"    def method(self, x: list[int]):\n"
                               L"        return x\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, variable_annotations_parse_and_are_ignored)
{
    std::string expected = (""
                            "x: int\n"
                            "y: list[int] = 1\n"
                            "class C:\n"
                            "    value: list[int]\n"
                            "    other: float = 2\n"
                            "def g():\n"
                            "    local: tuple[int]\n"
                            "    typed: int = 3\n"
                            "    return typed\n");
    std::string actual = parse(L"x: int\n"
                               L"y: list[int] = 1\n"
                               L"class C:\n"
                               L"    value: list[int]\n"
                               L"    other: float = 2\n"
                               L"def g():\n"
                               L"    local: tuple[int]\n"
                               L"    typed: int = 3\n"
                               L"    return typed\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, distinguishes_simple_and_non_simple_annotation_targets)
{
    test::ParsedFile parsed(L"x: int\n"
                            L"(x): int = 1\n"
                            L"obj.x: int\n"
                            L"obj[0]: int\n");
    const AstVector &ast = parsed.ast;
    const AstChildren &statements = ast.children[ast.root_node];
    ASSERT_EQ(4u, statements.size());
    EXPECT_TRUE(ast.kinds[statements[0]].node_kind ==
                AstNodeKind::STATEMENT_ANN_ASSIGN_SIMPLE);
    for(size_t i = 1; i < statements.size(); ++i)
    {
        EXPECT_TRUE(ast.kinds[statements[i]].node_kind ==
                    AstNodeKind::STATEMENT_ANN_ASSIGN_NON_SIMPLE);
    }
    for(int32_t stmt_idx: statements)
    {
        EXPECT_EQ(Value::None(), ast.constants[stmt_idx].value());
    }
    EXPECT_EQ("x: int\n(x): int = 1\nobj.x: int\nobj[0]: int\n",
              fmt::to_string(ast));
}

TEST(Parser, attribute_expression_and_assignment)
{
    std::string expected = ("obj.value\n"
                            "obj.value = 1\n"
                            "del obj.value\n"
                            "del value\n"
                            "del items[0]\n");
    std::string actual = parse(L"obj.value\n"
                               L"obj.value = 1\n"
                               L"del obj.value\n"
                               L"del value\n"
                               L"del items[0]\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, list_literals)
{
    std::string expected = ("[]\n"
                            "[1, 2, 3]\n"
                            "[1, 2]\n");
    std::string actual = parse(L"[]\n"
                               L"[1, 2, 3]\n"
                               L"[1, 2,]\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, tuple_literals)
{
    std::string expected = ("(())\n"
                            "((1,))\n"
                            "((1, 2, 3))\n"
                            "((1, 2))\n"
                            "(1 + 2) * 3\n");
    std::string actual = parse(L"()\n"
                               L"(1,)\n"
                               L"(1, 2, 3)\n"
                               L"(1, 2,)\n"
                               L"(1 + 2) * 3\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, dict_literals)
{
    std::string expected = ("{}\n"
                            "{1: 2, 3: 4}\n"
                            "{1: 2}\n");
    std::string actual = parse(L"{}\n"
                               L"{1: 2, 3: 4}\n"
                               L"{1: 2,}\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, subscript_expression_and_assignment)
{
    std::string expected = ("obj[1]\n"
                            "obj[idx] = value\n"
                            "obj[idx] += 1\n");
    std::string actual = parse(L"obj[1]\n"
                               L"obj[idx] = value\n"
                               L"obj[idx] += 1\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, missing_colon_in_if_stmt)
{
    expect_parse_error(L"if True\n"
                       L"    return 1\n",
                       "Expected token COLON, got NEWLINE at offset 7 (line 1, "
                       "column 8), near \"if True\"");
}

TEST(Parser, import_stmt)
{
    std::string expected = "import math, os.path as p\n";
    std::string actual = parse(L"import math, os.path as p\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, dotted_import_stmt)
{
    std::string expected = "import os.path\n";
    std::string actual = parse(L"import os.path\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, from_import_stmt)
{
    std::string expected = "from pkg.mod import value, other as alias\n";
    std::string actual = parse(L"from pkg.mod import value, other as alias\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, parenthesized_from_import_stmt)
{
    std::string expected = "from pkg.mod import value, other as alias\n";
    std::string actual = parse(L"from pkg.mod import (\n"
                               L"    value,\n"
                               L"    other as alias,\n"
                               L")\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, relative_from_import_stmt)
{
    std::string expected = "from ..pkg import value\n";
    std::string actual = parse(L"from ..pkg import value\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, class_def)
{
    std::string expected = ("class C:\n"
                            "    pass\n");
    std::string actual = parse(L"class C:\n"
                               L"    pass\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, class_def_with_bases_and_members)
{
    std::string expected = ("class C(Base1, Base2):\n"
                            "    value = 1\n"
                            "    def method(self):\n"
                            "        return self.value\n");
    std::string actual = parse(L"class C(Base1, Base2):\n"
                               L"    value = 1\n"
                               L"    def method(self):\n"
                               L"        return self.value\n");

    EXPECT_EQ(expected, actual);
}

TEST(Parser, for_stmt_target_not_supported)
{
    expect_parse_error(L"for a, b in pairs:\n"
                       L"    a\n",
                       "SyntaxError: assignment target must be a simple "
                       "variable, attribute, or subscript at offset 4 (line 1, "
                       "column 5), near "
                       "\"for a, b in pairs:\"");
}

TEST(Parser, yield_stmt_not_implemented)
{
    expect_parse_error(L"yield 1\n",
                       "SyntaxError: Not implemented: yield statement (token "
                       "YIELD) at offset 0 (line 1, column 1), near \"yield "
                       "1\"");
}

TEST(Parser, del_invalid_target_mentions_subscript)
{
    expect_parse_error(
        L"del items + 1\n",
        "SyntaxError: del target must be a variable, attribute, or subscript "
        "at offset 4 (line 1, column 5), near \"del items + 1\"");
}

TEST(Parser, tuple_assignment_target_not_supported)
{
    expect_parse_error(L"a, b = 1, 2\n",
                       "SyntaxError: assignment target must be a simple "
                       "variable, attribute, or subscript at offset 0 (line 1, "
                       "column 1), near "
                       "\"a, b = 1, 2\"");
}

TEST(Parser, expression_assignment_target_not_supported)
{
    expect_parse_error(L"a + b = 1\n",
                       "SyntaxError: assignment target must be a simple "
                       "variable, attribute, or subscript at offset 0 (line 1, "
                       "column 1), near "
                       "\"a + b = 1\"");
}

TEST(Parser, unexpected_token_reports_location)
{
    expect_parse_error(L")\n",
                       "SyntaxError: Unexpected token RPAR at offset 0 (line "
                       "1, column 1), near \")\"");
}

TEST(Parser, parse_error_reports_tab_expanded_column)
{
    expect_parse_error(L"if\tTrue\n"
                       L"    return 1\n",
                       "Expected token COLON, got NEWLINE at offset 7 (line 1, "
                       "column 13), near \"if\tTrue\"");
}

TEST(Parser, parse_error_reports_crlf_line_numbers)
{
    expect_parse_error(L"if True:\r\n"
                       L"    return (\r\n",
                       "SyntaxError: incomplete input at offset 24 (line 3, "
                       "column 1), near \"\"");
}

TEST(Parser, power_with_unary_exponent)
{
    test::ParsedFile parsed(L"2.0 ** -512\n");
    const AstVector &av = parsed.ast;
    int32_t expression = av.children[av.children[av.root_node][0]][0];
    EXPECT_EQ(AstKind(AstNodeKind::EXPRESSION_BINARY, AstOperatorKind::POWER),
              av.kinds[expression]);
    ASSERT_EQ(2u, av.children[expression].size());
    int32_t exponent = av.children[expression][1];
    EXPECT_EQ(AstKind(AstNodeKind::EXPRESSION_UNARY, AstOperatorKind::NEGATE),
              av.kinds[exponent]);
    ASSERT_EQ(1u, av.children[exponent].size());
    int32_t operand = av.children[exponent][0];
    EXPECT_EQ(AstKind(AstNodeKind::EXPRESSION_LITERAL, AstOperatorKind::NUMBER),
              av.kinds[operand]);
    EXPECT_EQ(Value::from_smi(512), av.constants[operand]);
}

TEST(Parser, power_rejects_malformed_exponent)
{
    expect_parse_error(L"2 ** -\n",
                       "SyntaxError: Unexpected token NEWLINE at offset 6 "
                       "(line 1, column 7), near \"2 ** -\"");
    expect_parse_error(L"2 ** + * 3\n",
                       "SyntaxError: Unexpected token STAR at offset 7 "
                       "(line 1, column 8), near \"2 ** + * 3\"");
}

TEST(Parser, conditional_expression_precedence_and_associativity)
{
    EXPECT_EQ("a or b if c and d else e or f\n",
              parse(L"a or b if c and d else e or f\n"));
    EXPECT_EQ("a if b else c if d else e\n",
              parse(L"a if b else c if d else e\n"));
    EXPECT_EQ("(a if b else c) if d else e\n",
              parse(L"(a if b else c) if d else e\n"));
    EXPECT_EQ("a if (b if c else d) else e\n",
              parse(L"a if (b if c else d) else e\n"));
    EXPECT_EQ("(a if b else c) + d\n", parse(L"(a if b else c) + d\n"));
}

TEST(Parser, conditional_expression_uses_ifexp_child_order)
{
    test::ParsedFile parsed(L"body if test else alternative\n");
    const AstVector &av = parsed.ast;
    int32_t expression = av.children[av.children[av.root_node][0]][0];
    ASSERT_TRUE(av.kinds[expression].node_kind == AstNodeKind::EXPRESSION_IF);
    const AstChildren &children = av.children[expression];
    ASSERT_EQ(3u, children.size());
    EXPECT_STREQ(L"test", string_as_wchar_t(TValue<String>::from_value_assumed(
                              av.constants[children[0]])));
    EXPECT_STREQ(L"body", string_as_wchar_t(TValue<String>::from_value_assumed(
                              av.constants[children[1]])));
    EXPECT_STREQ(L"alternative",
                 string_as_wchar_t(TValue<String>::from_value_assumed(
                     av.constants[children[2]])));
}

TEST(Parser, lambda_signature_and_precedence)
{
    EXPECT_EQ("lambda: lambda: 1\n"
              "(lambda x=1, /, y=2, *args, needed, z=3, **kw: "
              "x if needed else y)()\n"
              "f if flag else lambda *, value=1: value\n",
              parse(L"lambda: lambda: 1\n"
                    L"(lambda x=1, /, y=2, *args, needed, z=3, **kw,: "
                    L"x if needed else y)()\n"
                    L"f if flag else lambda *, value=1,: value\n"));

    test::ParsedFile parsed(L"(  lambda argument: argument, 2)\n");
    const AstVector &av = parsed.ast;
    int32_t tuple = av.children[av.children[av.root_node][0]][0];
    ASSERT_TRUE(av.kinds[tuple].node_kind == AstNodeKind::EXPRESSION_TUPLE);
    ASSERT_EQ(2u, av.children[tuple].size());
    int32_t lambda = av.children[tuple][0];
    ASSERT_TRUE(av.kinds[lambda].node_kind == AstNodeKind::EXPRESSION_LAMBDA);
    ASSERT_EQ(2u, av.children[lambda].size());
    EXPECT_EQ(3u, av.source_offsets[lambda]);
    EXPECT_TRUE(av.kinds[av.children[lambda][0]].node_kind ==
                AstNodeKind::PARAMETER_SIGNATURE);
    EXPECT_TRUE(av.kinds[av.children[lambda][1]].node_kind ==
                AstNodeKind::EXPRESSION_VARIABLE_REFERENCE);
}

TEST(Parser, conditional_expression_rejects_incomplete_syntax)
{
    for(const wchar_t *source: {L"a if b\n", L"a if else c\n", L"a if b else\n",
                                L"a if b else c = 1\n"})
    {
        EXPECT_TRUE(
            parse_ast_with_start_rule(source, StartRule::File).has_exception());
    }
}

TEST(Parser, expanded_call_arguments_preserve_source_structure)
{
    EXPECT_EQ("f(1, *a, x=2, *b, **c, y=3, **d)\n",
              parse(L"f(1, *a, x=2, *b, **c, y=3, **d)"));
    EXPECT_EQ("(obj.method)(*a, **b)\n", parse(L"obj.method(*a, **b)"));
    EXPECT_EQ("f(*a, 1)\n", parse(L"f(*a, 1)"));
}

TEST(Parser, expanded_calls_use_starred_and_optional_keyword_names)
{
    test::ParsedFile parsed(L"f(*a, named=b, **c)");
    size_t starred = 0, named = 0, unpacked = 0;
    for(size_t idx = 0; idx < parsed.ast.size(); ++idx)
    {
        if(parsed.ast.kinds[idx].node_kind ==
           AstNodeKind::CALL_ARGUMENT_STARRED)
        {
            ++starred;
            EXPECT_EQ(1u, parsed.ast.children[idx].size());
        }
        if(parsed.ast.kinds[idx].node_kind ==
           AstNodeKind::CALL_ARGUMENT_KEYWORD)
        {
            EXPECT_EQ(1u, parsed.ast.children[idx].size());
            if(parsed.ast.constants[idx].value().is_none())
                ++unpacked;
            else
                ++named;
        }
    }
    EXPECT_EQ(1u, starred);
    EXPECT_EQ(1u, named);
    EXPECT_EQ(1u, unpacked);
}

TEST(Parser, expanded_call_ordering_and_duplicate_names_are_checked)
{
    expect_parse_error(L"f(**a, *b)",
                       "SyntaxError: iterable argument unpacking follows "
                       "keyword argument unpacking");
    expect_parse_error(
        L"f(a=1, 2)",
        "SyntaxError: positional argument follows keyword argument");
    expect_parse_error(
        L"f(**a, 2)",
        "SyntaxError: positional argument follows keyword argument");
    expect_parse_error(L"f(a=1, **d, a=2)",
                       "SyntaxError: keyword argument repeated");
    expect_parse_error(L"f(a=1, *b, a=2)",
                       "SyntaxError: keyword argument repeated");
}

TEST(Parser, walrus_expressions_round_trip_with_required_parentheses)
{
    const wchar_t *sources[] = {
        L"(x := 1)\n",
        L"result = (x := (y := 2))\n",
        L"f(x := 1, key=(y := 2))\n",
        L"items = [x := 1, y := 2]\n",
        L"items = (x := 1, y := 2)\n",
        L"items[index := 1]\n",
        L"items[(lower := 1):(upper := 3):(step := 1)]\n",
        L"if x := 1 if flag else 2:\n    pass\n",
        L"while x := read():\n    pass\n",
        L"for x in (values := items):\n    pass\n",
        L"with (manager := make_manager()):\n    pass\n",
        L"def f(value=(default := 1)):\n    return (result := value)\n",
        L"class C(base := object):\n    value = (x := 1)\n",
    };
    for(const wchar_t *source: sources)
    {
        SCOPED_TRACE(unicode::encode_utf8(source));
        VirtualMachine vm;
        ThreadState::ActivationScope activation(vm.get_default_thread());
        CompilationUnit unit(source);
        TokenVector tokens = tokenize(vm.get_default_thread(), unit).value();
        auto ast = cl::parse(vm.get_default_thread(), tokens, StartRule::File);
        ASSERT_FALSE(ast.has_exception());
        std::string rendered = fmt::to_string(ast.value());
        SCOPED_TRACE(rendered);
        auto decoded = unicode::decode_utf8(rendered);
        ASSERT_TRUE(decoded.has_value());
        CompilationUnit round_trip_unit(decoded->c_str());
        TokenVector round_trip_tokens =
            tokenize(vm.get_default_thread(), round_trip_unit).value();
        auto round_trip_ast = cl::parse(vm.get_default_thread(),
                                        round_trip_tokens, StartRule::File);
        ASSERT_FALSE(round_trip_ast.has_exception());
        EXPECT_EQ(rendered, fmt::to_string(round_trip_ast.value()));
    }
    EXPECT_EQ("(x := 1)\n", parse(L"(x := 1)\n"));
}

TEST(Parser, walrus_rejects_invalid_targets_and_unparenthesized_contexts)
{
    const wchar_t *sources[] = {
        L"x := 1\n",
        L"result = x := 1\n",
        L"assert x := 1\n",
        L"def f():\n    return x := 1\n",
        L"f(key=x := 1)\n",
        L"f(*x := items)\n",
        L"f(**x := items)\n",
        L"items[x := 1:2]\n",
        L"items[1:x := 2]\n",
        L"items[::x := 2]\n",
        L"{x := 1: 2}\n",
        L"{1: x := 2}\n",
        L"for x in values := items:\n    pass\n",
        L"with manager := make_manager():\n    pass\n",
        L"(obj.attr := 1)\n",
        L"(items[0] := 1)\n",
        L"((x, y) := (1, 2))\n",
        L"((x) := 1)\n",
        L"(x := y := 1)\n",
        L"(__debug__ := 1)\n",
    };
    for(const wchar_t *source: sources)
    {
        SCOPED_TRACE(unicode::encode_utf8(source));
        test::VmTestContext context;
        test::expect_compile_python_error(context, source, L"SyntaxError");
    }
}
