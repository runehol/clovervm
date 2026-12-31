#include "builtin_types/bytes.h"
#include "builtin_types/float.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "bytecode/bytecode_decoder.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_builder.h"
#include "bytecode/code_object_print.h"
#include "compiler/codegen.h"
#include "compiler/codegen_scope_analysis.h"
#include "compiler/parser.h"
#include "object_model/function.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include "test_helpers.h"
#include <fmt/xchar.h>
#include <gtest/gtest.h>
#include <set>
#include <stdexcept>
#include <string>

using namespace cl;

std::string bytecode_str_from_file(const wchar_t *expr)
{
    test::VmTestContext test_context;
    CodeObject *code_obj = test_context.compile_file(expr);
    std::string actual = fmt::to_string(*code_obj);
    return actual;
}

std::string bytecode_str_from_interactive(const wchar_t *expr)
{
    test::VmTestContext test_context;
    Expected<CodeObject *> code_obj =
        test_context.thread()->compile(expr, StartRule::Interactive);
    EXPECT_TRUE(code_obj.has_value());
    return fmt::to_string(*code_obj.value());
}

std::string trusted_builtin_bytecode_str_from_file(const wchar_t *expr)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<String> module_name =
        test_context.vm().get_or_create_interned_string_value(
            L"<test-builtin>");
    ModuleObject *module = test_context.make_test_module_object(
        module_name, test_context.vm().global_builtins_module().raw_value());
    Expected<CodeObject *> code_obj = test_context.thread()->compile_in_module(
        expr, StartRule::File, module, LanguageMode::TrustedCloverExtensions);
    EXPECT_TRUE(code_obj.has_value());
    return fmt::to_string(*code_obj.value());
}

void expect_trusted_builtin_compile_python_error(
    const wchar_t *expr, const wchar_t *expected_type_name,
    const wchar_t *expected_message)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<String> module_name =
        test_context.vm().get_or_create_interned_string_value(
            L"<test-builtin>");
    ModuleObject *module = test_context.make_test_module_object(
        module_name, test_context.vm().global_builtins_module().raw_value());
    Expected<CodeObject *> code_obj = test_context.thread()->compile_in_module(
        expr, StartRule::File, module, LanguageMode::TrustedCloverExtensions);

    EXPECT_TRUE(code_obj.has_exception());
    ASSERT_EQ(PendingExceptionKind::Object,
              test_context.thread()->pending_exception_kind());
    TValue<Exception> exception =
        test_context.thread()->pending_exception_object();
    EXPECT_EQ(std::wstring(expected_type_name),
              string_as_wchar_t(
                  exception.extract()->get_shape()->get_class()->get_name()));
    EXPECT_EQ(std::wstring(expected_message),
              string_as_wchar_t(cl::test::native_exception_message(exception)));
}

// Keep this file intentionally small and structural. Interpreter tests own
// most semantic coverage; codegen tests should pin down bytecode shapes that
// matter for lowering strategy or calling conventions.

TEST(Codegen, simple2)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaSmi 1\n"
                           "    5 LShiftSmi 4, operator_ic[0]\n"
                           "    9 AddSmi 3, operator_ic[1]\n"
                           "   13 Return\n";
    std::string actual = bytecode_str_from_file(L"(1 << 4) + 3");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, assignment2)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaSmi 4\n"
        "    5 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "    8 LdaGlobal c[0], module_global_read_ic[0]\n"
        "   11 InPlaceAddSmi 7, operator_ic[0]\n"
        "   15 StaGlobal c[0], module_global_mutation_ic[1]\n"
        "   18 Return\n"
        "Constant 0: \"a\"\n";
    std::string actual = bytecode_str_from_file(L"a = 4\n"
                                                "a += 7\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen,
     augmented_arithmetic_selects_paired_register_and_immediate_opcodes)
{
    struct Case
    {
        const wchar_t *symbol;
        const char *reg;
        const char *immediate;
    };
    const Case cases[] = {
        {L"+", "Add", "AddSmi"},
        {L"-", "Sub", "SubSmi"},
        {L"*", "Mul", "MulSmi"},
        {L"@", "MatMul", nullptr},
        {L"/", "TrueDiv", nullptr},
        {L"//", "FloorDiv", "FloorDivSmi"},
        {L"**", "BinaryPow", "BinaryPowSmi"},
        {L"<<", "LShift", "LShiftSmi"},
        {L">>", "RShift", "RShiftSmi"},
        {L"%", "Mod", "ModSmi"},
        {L"|", "Or", "OrSmi"},
        {L"&", "And", "AndSmi"},
        {L"^", "Xor", "XorSmi"},
    };
    for(const Case &test: cases)
    {
        SCOPED_TRACE(test.reg);
        std::wstring source = L"def f(a, b):\n    a ";
        source += test.symbol;
        source += L"= b\n    a ";
        source += test.symbol;
        source += L"= 3\n    return a ";
        source += test.symbol;
        source += L" b\n";
        std::string actual = bytecode_str_from_file(source.c_str());
        EXPECT_NE(std::string::npos,
                  actual.find(std::string(" InPlace") + test.reg + " "));
        EXPECT_NE(std::string::npos,
                  actual.find(std::string(" ") + test.reg + " "));
        if(test.immediate != nullptr)
            EXPECT_NE(std::string::npos, actual.find(std::string(" InPlace") +
                                                     test.immediate + " 3,"));
    }
}

TEST(Codegen, attribute_augmented_assignment_selects_both_paired_forms)
{
    std::string actual = bytecode_str_from_file(L"def f(obj, rhs):\n"
                                                L"    obj.value += rhs\n"
                                                L"    obj.value += 3\n");
    EXPECT_NE(std::string::npos, actual.find(" InPlaceAdd "));
    EXPECT_NE(std::string::npos, actual.find(" InPlaceAddSmi 3,"));
}

TEST(Codegen, interactive_expression_returns_value)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaSmi 1\n"
                           "    5 AddSmi 2, operator_ic[0]\n"
                           "    9 Return\n";
    std::string actual = bytecode_str_from_interactive(L"1 + 2\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, binary_power_uses_cached_operator_bytecode)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaSmi 2\n"
                           "    5 BinaryPowSmi 3, operator_ic[0]\n"
                           "    9 Return\n";
    std::string actual = bytecode_str_from_file(L"2 ** 3\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, interactive_assignment_returns_none)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaSmi 4\n"
        "    5 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "    8 LdaNone\n"
        "    9 Return\n"
        "Constant 0: \"a\"\n";
    std::string actual = bytecode_str_from_interactive(L"a = 4\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, empty_file_returns_none)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaNone\n"
                           "    4 Return\n";
    std::string actual = bytecode_str_from_file(L"");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, break_outside_loop_is_compile_error)
{
    test::VmTestContext test_context;
    test::expect_compile_python_error(test_context, L"break\n", L"SyntaxError",
                                      L"'break' outside loop");
}

TEST(Codegen, continue_outside_loop_is_compile_error)
{
    test::VmTestContext test_context;
    test::expect_compile_python_error(test_context, L"continue\n",
                                      L"SyntaxError",
                                      L"'continue' not properly in loop");
}

TEST(Codegen, function_parameter_count_respects_keyword_binding_limit)
{
    std::wstring parameters;
    for(uint32_t i = 0; i < 65534; ++i)
        parameters += L"p" + std::to_wstring(i) + L", ";
    parameters += L"*, last";
    test::VmTestContext context;
    std::wstring source = L"def f(" + parameters + L"):\n    return last\n";
    ASSERT_TRUE(
        context.thread()->compile(source.c_str(), StartRule::File).has_value());

    source = L"def f(" + parameters + L", **kwargs):\n    return last\n";
    test::expect_compile_python_error(
        context, source.c_str(), L"OverflowError",
        L"functions support at most 65535 parameters");
}

TEST(Codegen, default_parameter_span_limit_is_compile_error)
{
    std::wstring source = L"def f(";
    for(uint32_t idx = 0; idx < 65; ++idx)
    {
        if(idx != 0)
        {
            source += L", ";
        }
        source += L"a";
        source += std::to_wstring(idx);
        source += L"=";
        source += std::to_wstring(idx);
    }
    source += L"):\n"
              L"    pass\n";

    test::VmTestContext test_context;
    test::expect_compile_python_error(
        test_context, source.c_str(), L"SyntaxError",
        L"default parameter span exceeds mask capacity");
}

TEST(Codegen, class_keyword_arguments_are_compile_error)
{
    test::VmTestContext test_context;
    test::expect_compile_python_error(
        test_context,
        L"class C(metaclass=type):\n"
        L"    pass\n",
        L"SyntaxError", L"class keyword arguments are not implemented yet");
}

TEST(Codegen, temporary_register_indexing_tracks_range_growth)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<registers>"));
    CodeObjectBuilder::TemporaryReg regs(builder, 2);
    EXPECT_EQ(-5, regs[0]);
    EXPECT_EQ(-6, regs[1]);
#ifndef NDEBUG
    EXPECT_DEATH((void)regs[2], "index < n_regs");
#endif
    RegisterIndex third = regs.append();
    EXPECT_EQ(regs[1] - 1, third);
    EXPECT_EQ(third, regs[2]);
}

TEST(Codegen, register_operands_round_trip_at_signed_byte_limits)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Scope *scope = context.vm().make_immortal_internal_raw<Scope>(
        context.thread(), nullptr);
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), scope,
        context.vm().get_or_create_interned_string_value(L"<registers>"));
    builder.configure_positional_function(127);  // Padded to 128.
    uint32_t pc;
    {
        CodeObjectBuilder::TemporaryReg t(builder, 128);
        pc = builder.emit_mov(0, t[123], parameter_register(125)).value();
        builder.emit_mov(0, t[124], parameter_register(126)).value();
        builder.emit_return(0).value();
    }
    CodeObject *code = builder.finalize().value();
    BytecodeInstruction mov = decode_instruction(*code, pc);
    ASSERT_EQ(1u, mov.sources().size());
    ASSERT_EQ(1u, mov.destinations().size());
    EXPECT_EQ(127, mov.sources()[0].frame_offset);
    EXPECT_EQ(-128, mov.destinations()[0].frame_offset);
    EXPECT_EQ(OperandWidth::Default, mov.width());
    auto wide = decode_instruction(*code, mov.next_pc_offset());
    EXPECT_EQ(OperandWidth::Wide16, wide.width());
    EXPECT_EQ(128, wide.sources()[0].frame_offset);
    EXPECT_EQ(-129, wide.destinations()[0].frame_offset);
}

TEST(Codegen, adding_parameters_keeps_local_register_numbers)
{
    test::VmTestContext context;
    for(const wchar_t *source: {L"def f():\n    x = 1\n    return x\n",
                                L"def f(a):\n    x = 1\n    return x\n",
                                L"def f(a, b):\n    x = 1\n    return x\n"})
    {
        CodeObject *code = context.compile_file(source)
                               ->constant_table[0]
                               .value()
                               .get_ptr<CodeObject>();
        auto store =
            decode_instruction(*code, bytecode_length(Bytecode::Enter));
        ASSERT_EQ(Bytecode::MovSmi, store.semantic_opcode());
        EXPECT_EQ(-5, store.operands()[0].register_index());
        EXPECT_EQ(code->function_signature.n_parameters + 1,
                  code->get_local_scope_ptr()->size());
    }
}

TEST(Codegen, mov_smi_widens_for_distant_local)
{
    std::wstring source = L"def f():\n";
    for(int32_t idx = 0; idx < 129; ++idx)
        source += L"    local" + std::to_wstring(idx) + L" = 1\n";
    std::string bytecode = bytecode_str_from_file(source.c_str());
    EXPECT_NE(std::string::npos, bytecode.find("Wide16 MovSmi r128, 1"));
}

TEST(Codegen, unresolved_jump_target_does_not_mask_codegen_error)
{
    test::VmTestContext test_context;
    test::expect_compile_python_error(
        test_context,
        L"if condition:\n"
        L"    class C(metaclass=type):\n"
        L"        pass\n",
        L"SyntaxError", L"class keyword arguments are not implemented yet");
}

TEST(Codegen, code_object_builder_reuses_duplicate_constants)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    TValue<String> module_name =
        test_context.vm().get_or_create_interned_string_value(L"module");
    ModuleObject *module = test_context.make_test_module_object(
        module_name, test_context.vm().global_builtins_module().raw_value());
    TValue<String> code_name =
        test_context.vm().get_or_create_interned_string_value(L"code");
    CodeObjectBuilder builder(&test_context.vm(), nullptr,
                              TValue<ModuleObject>::from_oop(module), nullptr,
                              code_name);
    TValue<String> name =
        test_context.vm().get_or_create_interned_string_value(L"name");

    EXPECT_EQ(0u, builder.allocate_constant(name).value());
    EXPECT_EQ(0u, builder.allocate_constant(name).value());
    EXPECT_EQ(1u, builder.allocate_constant(Value::from_smi(7)).value());
    EXPECT_EQ(1u, builder.allocate_constant(Value::from_smi(7)).value());

    CodeObject *code_obj = builder.finalize().value();
    EXPECT_EQ(size_t(2), code_obj->constant_table.size());
}

TEST(Codegen, import_statement_uses_import_name_and_normal_store)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaNone\n"
        "    4 ImportName c[0], 0\n"
        "    7 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "   10 Return\n"
        "Constant 0: \"assignment\"\n";
    std::string actual = bytecode_str_from_file(L"import assignment\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, multiple_import_statement_loops_over_aliases)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaNone\n"
        "    4 ImportName c[0], 0\n"
        "    7 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "   10 LdaNone\n"
        "   11 ImportName c[1], 0\n"
        "   14 ImportFrom c[2]\n"
        "   16 StaGlobal c[3], module_global_mutation_ic[1]\n"
        "   19 Return\n"
        "Constant 0: \"assignment\"\n"
        "Constant 1: \"pkg.mod\"\n"
        "Constant 2: \"mod\"\n"
        "Constant 3: \"alias\"\n";
    std::string actual =
        bytecode_str_from_file(L"import assignment, pkg.mod as alias\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, dotted_import_statement_imports_full_name_and_stores_head)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaNone\n"
        "    4 ImportName c[0], 0\n"
        "    7 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "   10 Return\n"
        "Constant 0: \"pkg.mod\"\n"
        "Constant 1: \"pkg\"\n";
    std::string actual = bytecode_str_from_file(L"import pkg.mod\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, from_import_statement_uses_fromlist_and_import_from)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #2\n"
        "    3 LdaConstant c[0]\n"
        "    5 ImportName c[1], 0\n"
        "    8 Star0\n"
        "    9 Ldar0\n"
        "   10 ImportFrom c[2]\n"
        "   12 StaGlobal c[2], module_global_mutation_ic[0]\n"
        "   15 Ldar0\n"
        "   16 ImportFrom c[3]\n"
        "   18 StaGlobal c[4], module_global_mutation_ic[1]\n"
        "   21 Return\n"
        "Constant 0: (\"marker\", \"value\")\n"
        "Constant 1: \"assignment\"\n"
        "Constant 2: \"marker\"\n"
        "Constant 3: \"value\"\n"
        "Constant 4: \"alias\"\n";
    std::string actual = bytecode_str_from_file(
        L"from assignment import marker, value as alias\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, parenthesized_from_import_statement_matches_flat_form)
{
    std::string flat = bytecode_str_from_file(
        L"from assignment import marker, value as alias\n");
    std::string parenthesized =
        bytecode_str_from_file(L"from assignment import (\n"
                               L"    marker,\n"
                               L"    value as alias,\n"
                               L")\n");

    EXPECT_EQ(flat, parenthesized);
}

TEST(Codegen, star_from_import_statement_uses_import_star_intrinsic)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaConstant c[0]\n"
                           "    5 ImportName c[1], 0\n"
                           "    8 CallRuntimeIntrinsic0 ImportStar\n"
                           "   10 Return\n"
                           "Constant 0: (\"*\",)\n"
                           "Constant 1: \"assignment\"\n";
    std::string actual = bytecode_str_from_file(L"from assignment import *\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, relative_from_import_statement_emits_level)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaConstant c[0]\n"
        "    5 ImportName c[1], 1\n"
        "    8 ImportFrom c[2]\n"
        "   10 StaGlobal c[2], module_global_mutation_ic[0]\n"
        "   13 Return\n"
        "Constant 0: (\"marker\",)\n"
        "Constant 1: \"assignment\"\n"
        "Constant 2: \"marker\"\n";
    std::string actual =
        bytecode_str_from_file(L"from .assignment import marker\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, if_elif_else)
{
    const wchar_t *test_case = L"if a:\n"
                               "    b = 1\n"
                               "elif c:\n"
                               "    b = 2\n"
                               "else:\n"
                               "    b = 3\n"
                               "b\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaGlobal c[0], module_global_read_ic[0]\n"
        "    6 JumpIfFalse operator_ic[0], 19\n"
        "   11 LdaSmi 1\n"
        "   13 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "   16 Jump 40\n"
        "   19 LdaGlobal c[2], module_global_read_ic[1]\n"
        "   22 JumpIfFalse operator_ic[1], 35\n"
        "   27 LdaSmi 2\n"
        "   29 StaGlobal c[1], module_global_mutation_ic[1]\n"
        "   32 Jump 40\n"
        "   35 LdaSmi 3\n"
        "   37 StaGlobal c[1], module_global_mutation_ic[2]\n"
        "   40 LdaGlobal c[1], module_global_read_ic[2]\n"
        "   43 Return\n"
        "Constant 0: \"a\"\n"
        "Constant 1: \"b\"\n"
        "Constant 2: \"c\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, while_short_circuit_polls_on_every_backedge)
{
    test::VmTestContext context;
    CodeObject *code =
        context.compile_file(L"while a or not (b < c < d):\n    x = 1\n");
    int backedges = 0;
    for(uint32_t pc = 0; pc < code->size();)
    {
        auto instruction = decode_instruction(*code, pc);
        pc = instruction.next_pc_offset();
        auto target = instruction.jump_target_pc_offset();
        if(!target)
            continue;
        Bytecode op = instruction.semantic_opcode();
        if(*target < pc)
        {
            EXPECT_EQ(backedges == 0 ? Bytecode::LoopJumpIfTrue
                                     : Bytecode::LoopJumpIfFalse,
                      op);
            ++backedges;
        }
        else
        {
            EXPECT_NE(Bytecode::LoopJumpIfTrue, op);
            EXPECT_NE(Bytecode::LoopJumpIfFalse, op);
        }
    }
    EXPECT_EQ(3, backedges);
}

TEST(Codegen, while_else)
{
    const wchar_t *test_case = L"a = 2\n"
                               "b = 0\n"
                               "while a:\n"
                               "    a -= 1\n"
                               "else:\n"
                               "    b = 7\n"
                               "b\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaSmi 2\n"
        "    5 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "    8 LdaSmi 0\n"
        "   10 StaGlobal c[1], module_global_mutation_ic[1]\n"
        "   13 LdaGlobal c[0], module_global_read_ic[0]\n"
        "   16 JumpIfFalse operator_ic[0], 39\n"
        "   21 LdaGlobal c[0], module_global_read_ic[1]\n"
        "   24 InPlaceSubSmi 1, operator_ic[1]\n"
        "   28 StaGlobal c[0], module_global_mutation_ic[2]\n"
        "   31 LdaGlobal c[0], module_global_read_ic[2]\n"
        "   34 LoopJumpIfTrue operator_ic[2], 21\n"
        "   39 LdaSmi 7\n"
        "   41 StaGlobal c[1], module_global_mutation_ic[3]\n"
        "   44 LdaGlobal c[1], module_global_read_ic[3]\n"
        "   47 Return\n"
        "Constant 0: \"a\"\n"
        "Constant 1: \"b\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, function_multiple_parameters)
{
    const wchar_t *test_case = L"def add3(a, b, c):\n"
                               "    return a + b + c\n"
                               "add3(1, 2, 3)\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #4\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 LdaGlobalTo c[1], module_global_read_ic[0], r0\n"
        "   12 MovSmi r1, 1\n"
        "   15 MovSmi r2, 2\n"
        "   18 MovSmi r3, 3\n"
        "   21 CallPositional r0, {r1..r3}, call_ic[0]\n"
        "   26 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 Ldar p1\n"
        "    5 Add p0, operator_ic[0]\n"
        "    9 Star0\n"
        "   10 Ldar p2\n"
        "   12 Add r0, operator_ic[1]\n"
        "   16 Return\n"
        "   17 LdaNone\n"
        "   18 Return\n"
        "\n"
        "Constant 1: \"add3\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, positional_calls_reuse_nested_argument_temporaries)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"f(a, g(b, h(c, d)), e)\n");
    // At the deepest call only f, a, g, b, h, c and d need slots.
    EXPECT_EQ(7u, code->n_temporaries);
    EXPECT_EQ(8, decode_instruction(*code, 0).operands()[0].value);
    std::string actual = fmt::to_string(*code);
    EXPECT_NE(std::string::npos, actual.find("CallPositional r4, {r5..r6}"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional r2, {r3..r4}"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional r0, {r1..r3}"));

    EXPECT_EQ(3u, context.compile_file(L"f(g(a))\n")->n_temporaries);
    EXPECT_EQ(4u, context.compile_file(L"f(a, g(b))\n")->n_temporaries);
}

TEST(Codegen, positional_arguments_keep_direct_register_writes)
{
    std::string actual =
        bytecode_str_from_file(L"def caller(f, local):\n"
                               L"    return f(1, local, value)\n");
    EXPECT_NE(std::string::npos, actual.find("MovSmi r1, 1"));
    EXPECT_NE(std::string::npos, actual.find("Mov r2, p1"));
    EXPECT_NE(std::string::npos,
              actual.find("LdaGlobalTo c[0], module_global_read_ic[0], r3"));
}

TEST(Codegen, function_keyword_call)
{
    const wchar_t *test_case = L"def add3(a, b, c):\n"
                               "    return a + b + c\n"
                               "add3(1, c=3, b=2)\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #4\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 LdaGlobalTo c[1], module_global_read_ic[0], r0\n"
        "   12 MovSmi r1, 1\n"
        "   15 MovSmi r2, 3\n"
        "   18 MovSmi r3, 2\n"
        "   21 CallKeyword r0, {r1:1}, kw_values={r2..r3}, kw=(\"c\", \"b\"), "
        "keyword_call_ic[0]\n"
        "   29 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 Ldar p1\n"
        "    5 Add p0, operator_ic[0]\n"
        "    9 Star0\n"
        "   10 Ldar p2\n"
        "   12 Add r0, operator_ic[1]\n"
        "   16 Return\n"
        "   17 LdaNone\n"
        "   18 Return\n"
        "\n"
        "Constant 1: \"add3\"\n"
        "Constant 2: (\"c\", \"b\")\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, keyword_calls_reuse_nested_argument_temporaries)
{
    test::VmTestContext context;
    // Only f, a, g, b and c are live while evaluating x.
    CodeObject *function = context.compile_file(L"f(a, x=g(b, c), y=d)\n");
    EXPECT_EQ(5u, function->n_temporaries);
    EXPECT_EQ(6, decode_instruction(*function, 0).operands()[0].value);

    CodeObject *method = context.compile_file(L"obj.f(a, x=g(b, c), y=d)\n");
    EXPECT_EQ(6u, method->n_temporaries);
    EXPECT_EQ(6, decode_instruction(*method, 0).operands()[0].value);
    EXPECT_NE(std::string::npos,
              fmt::to_string(*method).find(
                  "CallMethodKeyword {r0..r2}, kw_values={r3..r4}"));
}

TEST(Codegen, empty_positional_spans_reuse_the_callable_register)
{
    test::VmTestContext context;
    CodeObject *plain = context.compile_file(L"f()\n");
    EXPECT_EQ(1u, plain->n_temporaries);

    CodeObject *keyword = context.compile_file(L"f(x=1)\n");
    EXPECT_EQ(2u, keyword->n_temporaries);
    EXPECT_NE(std::string::npos,
              fmt::to_string(*keyword).find(
                  "CallKeyword r0, {r0:0}, kw_values={r1:1}"));
}

TEST(Codegen, function_defaults_use_create_function_with_defaults)
{
    const wchar_t *test_case = L"def f(a, b=2):\n"
                               "    return a + b\n"
                               "f(1)\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #2\n"
        "    3 MovSmi r0, 2\n"
        "    6 CreateTuple {r0:1}\n"
        "    9 Star1\n"
        "   10 CreateFunctionWithDefaults c[0], r1\n"
        "   13 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "   16 LdaGlobalTo c[1], module_global_read_ic[0], r0\n"
        "   20 MovSmi r1, 1\n"
        "   23 CallPositional r0, {r1:1}, call_ic[0]\n"
        "   28 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 Ldar p1\n"
        "    5 Add p0, operator_ic[0]\n"
        "    9 Return\n"
        "   10 LdaNone\n"
        "   11 Return\n"
        "\n"
        "Constant 1: \"f\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, function_varargs_parameter_layout)
{
    test::VmTestContext test_context;
    CodeObject *module_code =
        test_context.compile_file(L"def f(a, b=1, *args):\n"
                                  L"    return args\n");
    CodeObject *function_code =
        module_code->constant_table[0].value().get_ptr<CodeObject>();

    EXPECT_EQ(3, function_code->function_signature.n_parameters);
    EXPECT_EQ(2, function_code->function_signature.n_positional_parameters);
    EXPECT_EQ(2, function_code->function_signature.n_pos_or_kw_parameters);
    EXPECT_EQ(1u, function_code->function_signature.first_default_slot);
    EXPECT_EQ(1u, function_code->function_signature.default_presence_mask);
    EXPECT_FALSE(
        function_code->function_signature.has_required_keyword_only_parameters);
    ASSERT_EQ(2u, function_code->function_keyword_remap.size());
    EXPECT_STREQ(L"a", string_as_wchar_t(TValue<String>::from_value_assumed(
                           function_code->function_keyword_remap.name_at(0))));
    EXPECT_EQ(0u, function_code->function_keyword_remap.parameter_index_at(0));
    EXPECT_STREQ(L"b", string_as_wchar_t(TValue<String>::from_value_assumed(
                           function_code->function_keyword_remap.name_at(1))));
    EXPECT_EQ(1u, function_code->function_keyword_remap.parameter_index_at(1));
    EXPECT_TRUE(function_code->has_varargs());
    EXPECT_EQ(6, function_code->interpreter_above_fp_slots);
}

static void collect_lexical_qualnames(const CodeObject &code,
                                      std::multiset<std::wstring> &names)
{
    for(const auto &constant: code.constant_table)
    {
        CodeObject *child = try_native_cast<CodeObject>(constant.value());
        if(auto *body = try_native_cast<Function>(constant.value()))
            child = body->code_object.extract();
        if(child != nullptr)
        {
            auto qualname = child->lexical_qualname.value();
            ASSERT_TRUE(qualname.has_value());
            names.emplace(string_view(qualname.value()));
            collect_lexical_qualnames(*child, names);
        }
    }
}

TEST(Codegen, lexical_qualnames_follow_definition_scopes)
{
    test::VmTestContext context;
    CodeObject *module =
        context.compile_file(L"def outer():\n"
                             L"    global exported, Exported\n"
                             L"    def exported():\n"
                             L"        return lambda: 1\n"
                             L"    class Exported:\n"
                             L"        __qualname__ = 'alias'\n"
                             L"        def method(self): pass\n"
                             L"    class Local:\n"
                             L"        class Nested:\n"
                             L"            def method(self, x=lambda: 2):\n"
                             L"                def inner(): return x\n"
                             L"                return inner\n"
                             L"    return lambda: lambda: 3\n");
    EXPECT_FALSE(module->lexical_qualname.value().has_value());
    std::multiset<std::wstring> actual;
    collect_lexical_qualnames(*module, actual);
    const std::multiset<std::wstring> expected = {
        L"outer",
        L"exported",
        L"exported.<locals>.<lambda>",
        L"Exported",
        L"Exported.method",
        L"outer.<locals>.Local",
        L"outer.<locals>.Local.Nested",
        L"outer.<locals>.Local.Nested.method",
        L"outer.<locals>.Local.Nested.<lambda>",
        L"outer.<locals>.Local.Nested.method.<locals>.inner",
        L"outer.<locals>.<lambda>",
        L"outer.<locals>.<lambda>.<locals>.<lambda>"};
    EXPECT_EQ(expected, actual);
}

TEST(Codegen, lambda_has_source_offsets_and_returns_its_body)
{
    test::VmTestContext context;
    std::wstring source = L"def outer(x):\n    return lambda y=2: x + y\n";
    CodeObject *module = context.compile_file(source.c_str());
    CodeObject *outer = module->constant_table[0].value().get_ptr<CodeObject>();
    CodeObject *lambda = outer->constant_table[0].value().get_ptr<CodeObject>();
    EXPECT_STREQ(L"<lambda>", string_as_wchar_t(lambda->name.value()));
    EXPECT_EQ(1u, lambda->n_freevars);
    uint32_t lambda_offset = uint32_t(source.find(L"lambda"));
    uint32_t body_offset = uint32_t(source.find(L'+'));
    EXPECT_EQ(Bytecode::Enter,
              decode_instruction(*lambda, 0).semantic_opcode());
    EXPECT_EQ(lambda_offset, lambda->source_offsets[0]);

    bool saw_function_value = false;
    for(uint32_t pc = 0; pc < outer->size();)
    {
        auto instruction = decode_instruction(*outer, pc);
        if(instruction.semantic_opcode() ==
           Bytecode::CreateFunctionWithDefaultsAndClosure)
        {
            saw_function_value = true;
            EXPECT_EQ(lambda_offset, outer->source_offsets[pc]);
            EXPECT_EQ(Bytecode::Return,
                      decode_instruction(*outer, instruction.next_pc_offset())
                          .semantic_opcode());
        }
        pc = instruction.next_pc_offset();
    }
    EXPECT_TRUE(saw_function_value);

    bool saw_return = false;
    for(uint32_t pc = 0; pc < lambda->size();)
    {
        auto instruction = decode_instruction(*lambda, pc);
        if(instruction.semantic_opcode() == Bytecode::Return)
        {
            saw_return = true;
            EXPECT_EQ(body_offset, lambda->source_offsets[pc]);
            EXPECT_EQ(lambda->size(), instruction.next_pc_offset());
        }
        pc = instruction.next_pc_offset();
    }
    EXPECT_TRUE(saw_return);
}

TEST(Codegen, function_positional_only_parameter_layout)
{
    test::VmTestContext test_context;
    CodeObject *module_code =
        test_context.compile_file(L"def f(a, b, /, c, *, d=4):\n"
                                  L"    return a\n");
    CodeObject *function_code =
        module_code->constant_table[0].value().get_ptr<CodeObject>();

    EXPECT_EQ(4, function_code->function_signature.n_parameters);
    EXPECT_EQ(3, function_code->function_signature.n_positional_parameters);
    EXPECT_EQ(2, function_code->function_signature.n_posonly_parameters);
    EXPECT_EQ(1, function_code->function_signature.n_pos_or_kw_parameters);
    EXPECT_EQ(1, function_code->function_signature.n_kwonly_parameters);
    ASSERT_EQ(2u, function_code->function_keyword_remap.size());
    EXPECT_STREQ(L"c", string_as_wchar_t(TValue<String>::from_value_assumed(
                           function_code->function_keyword_remap.name_at(0))));
    EXPECT_EQ(2u, function_code->function_keyword_remap.parameter_index_at(0));
    EXPECT_STREQ(L"d", string_as_wchar_t(TValue<String>::from_value_assumed(
                           function_code->function_keyword_remap.name_at(1))));
    EXPECT_EQ(3u, function_code->function_keyword_remap.parameter_index_at(1));
}

TEST(Codegen, function_kwargs_parameter_layout)
{
    test::VmTestContext test_context;
    CodeObject *module_code =
        test_context.compile_file(L"def f(a, *args, b=2, **kwargs):\n"
                                  L"    return kwargs\n");
    CodeObject *function_code =
        module_code->constant_table[0].value().get_ptr<CodeObject>();

    EXPECT_EQ(4, function_code->function_signature.n_parameters);
    EXPECT_EQ(1, function_code->function_signature.n_positional_parameters);
    EXPECT_EQ(1, function_code->function_signature.n_pos_or_kw_parameters);
    EXPECT_EQ(1, function_code->function_signature.n_kwonly_parameters);
    EXPECT_EQ(2u, function_code->function_signature.first_default_slot);
    EXPECT_EQ(1u, function_code->function_signature.default_presence_mask);
    ASSERT_EQ(2u, function_code->function_keyword_remap.size());
    EXPECT_STREQ(L"a", string_as_wchar_t(TValue<String>::from_value_assumed(
                           function_code->function_keyword_remap.name_at(0))));
    EXPECT_EQ(0u, function_code->function_keyword_remap.parameter_index_at(0));
    EXPECT_STREQ(L"b", string_as_wchar_t(TValue<String>::from_value_assumed(
                           function_code->function_keyword_remap.name_at(1))));
    EXPECT_EQ(2u, function_code->function_keyword_remap.parameter_index_at(1));
    EXPECT_TRUE(function_code->has_varargs());
    EXPECT_TRUE(function_code->has_kwargs());
}

TEST(Codegen, function_copies_hot_call_signature_from_code_object)
{
    test::VmTestContext test_context;
    ThreadState::ActivationScope activation_scope(test_context.thread());
    CodeObject *module_code =
        test_context.compile_file(L"def f(a, b=1, *args):\n"
                                  L"    return args\n"
                                  L"f\n");

    Value function_value =
        test_context.thread()->run_clovervm_code_object(module_code);
    ASSERT_TRUE(has_native_layout<Function>(function_value));
    Function *function = native_cast<Function>(function_value);
    CodeObject *function_code = function->code_object.extract();

    EXPECT_EQ(function_code->function_signature.n_parameters,
              function->call_signature.function.n_parameters);
    EXPECT_EQ(4 * sizeof(Value),
              function_code->function_signature.argument_bytes);
    EXPECT_EQ(function_code->function_signature.argument_bytes,
              function->call_signature.function.argument_bytes);
    EXPECT_EQ(function_code->function_signature.n_positional_parameters,
              function->call_signature.function.n_positional_parameters);
    EXPECT_EQ(function_code->function_signature.n_pos_or_kw_parameters,
              function->call_signature.function.n_pos_or_kw_parameters);
    EXPECT_EQ(function_code->function_signature.first_default_slot,
              function->call_signature.function.first_default_slot);
    EXPECT_EQ(function_code->function_signature.default_presence_mask,
              function->call_signature.function.default_presence_mask);
    EXPECT_EQ(
        function_code->function_signature.has_required_keyword_only_parameters,
        function->call_signature.function.has_required_keyword_only_parameters);
    EXPECT_EQ(function_code->function_signature.parameter_flags,
              function->call_signature.function.parameter_flags);
    EXPECT_EQ(1u, function_code->function_signature.first_default_slot);
    EXPECT_EQ(1u, function->call_signature.min_positional_arity);
    EXPECT_EQ(Function::VarArgs, function->call_signature.max_positional_arity);
}

TEST(Codegen, function_default_presence_mask_tracks_holes)
{
    test::VmTestContext test_context;
    CodeObject *module_code =
        test_context.compile_file(L"def f(a=1, *args, b, c=3):\n"
                                  L"    return a\n");
    CodeObject *function_code =
        module_code->constant_table[0].value().get_ptr<CodeObject>();

    EXPECT_EQ(0u, function_code->function_signature.first_default_slot);
    EXPECT_EQ(0b1001u, function_code->function_signature.default_presence_mask);
    EXPECT_TRUE(
        function_code->function_signature.has_required_keyword_only_parameters);
}

TEST(Codegen, parameter_frame_offsets_are_padded_to_abi_alignment)
{
    test::VmTestContext test_context;
    CodeObject *one_param = test_context.compile_file(L"def f(a):\n"
                                                      L"    return a\n");
    EXPECT_EQ(4, one_param->constant_table[0]
                     .value()
                     .get_ptr<CodeObject>()
                     ->interpreter_above_fp_slots);

    CodeObject *two_params = test_context.compile_file(L"def f(a, b):\n"
                                                       L"    return a\n");
    EXPECT_EQ(4, two_params->constant_table[0]
                     .value()
                     .get_ptr<CodeObject>()
                     ->interpreter_above_fp_slots);

    CodeObject *three_params = test_context.compile_file(L"def f(a, b, c):\n"
                                                         L"    return a\n");
    EXPECT_EQ(6, three_params->constant_table[0]
                     .value()
                     .get_ptr<CodeObject>()
                     ->interpreter_above_fp_slots);

    CodeObject *four_params = test_context.compile_file(L"def f(a, b, c, d):\n"
                                                        L"    return a\n");
    EXPECT_EQ(6, four_params->constant_table[0]
                     .value()
                     .get_ptr<CodeObject>()
                     ->interpreter_above_fp_slots);
}

TEST(Codegen, binary_expression_reuses_local_register_operand)
{
    const wchar_t *test_case = L"def add(a, b):\n"
                               "    return a + b\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 Ldar p1\n"
        "    5 Add p0, operator_ic[0]\n"
        "    9 Return\n"
        "   10 LdaNone\n"
        "   11 Return\n"
        "\n"
        "Constant 1: \"add\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, comparison_reuses_local_register_operand)
{
    const wchar_t *test_case = L"def lt(a, b):\n"
                               "    return a < b\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 Ldar p1\n"
        "    5 TestLess p0, operator_ic[0]\n"
        "    9 Return\n"
        "   10 LdaNone\n"
        "   11 Return\n"
        "\n"
        "Constant 1: \"lt\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, equality_emits_paired_operator_check_byte)
{
    test::VmTestContext test_context;
    const wchar_t *test_case = L"def eq(a, b):\n"
                               "    return a == b\n";
    CodeObject *module_code = test_context.compile_file(test_case);
    CodeObject *function_code =
        module_code->constant_table[0].value().get_ptr<CodeObject>();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 Ldar p1\n"
        "    5 TestEqual p0, operator_ic[0]\n"
        "    9 Return\n"
        "   10 LdaNone\n"
        "   11 Return\n"
        "\n"
        "Constant 1: \"eq\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
    EXPECT_EQ(std::string::npos, actual.find("CheckOperatorNotImplemented"));
}

TEST(Codegen, membership_uses_operator_cache_without_notimplemented_check)
{
    const wchar_t *test_case = L"def contains(needle, container):\n"
                               "    return needle in container\n"
                               "def excludes(needle, container):\n"
                               "    return needle not in container\n";

    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_NE(std::string::npos, actual.find("Contains p0, operator_ic[0]"));
    EXPECT_NE(std::string::npos, actual.find("ToBool"));
    EXPECT_NE(std::string::npos, actual.find("ToBoolNot"));
    EXPECT_EQ(std::string::npos, actual.find("CheckOperatorNotImplemented"));
}

TEST(Codegen, matmul_uses_cached_operator_without_smi_shortcut)
{
    const wchar_t *test_case = L"def matmul_with_constant(left):\n"
                               "    return left @ 2\n"
                               "def constant_matmul(right):\n"
                               "    return 2 @ right\n";

    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_NE(std::string::npos, actual.find("MatMul"));
    EXPECT_EQ(std::string::npos, actual.find("MatMulSmi"));
}

TEST(Codegen, assert_statement_uses_explicit_failure_path)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaFalse\n"
                           "    4 JumpIfTrue operator_ic[0], 10\n"
                           "    9 RaiseAssertionError\n"
                           "   10 Return\n";
    std::string actual = bytecode_str_from_file(L"assert False\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, assert_statement_message_is_only_evaluated_on_failure)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaFalse\n"
                           "    4 JumpIfTrue operator_ic[0], 12\n"
                           "    9 LdaConstant c[0]\n"
                           "   11 RaiseAssertionErrorWithMessage\n"
                           "   12 Return\n"
                           "Constant 0: \"lol\"\n";
    std::string actual = bytecode_str_from_file(L"assert False, \"lol\"\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, raise_statement_evaluates_expression_and_unwinds)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaGlobal c[0], module_global_read_ic[0]\n"
                           "    6 RaiseUnwind\n"
                           "    7 Return\n"
                           "Constant 0: \"ValueError\"\n";
    std::string actual = bytecode_str_from_file(L"raise ValueError\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, try_bare_except_emits_exception_table)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaGlobal c[0], module_global_read_ic[0]\n"
        "    6 RaiseUnwind\n"
        "    7 Jump 19\n"
        "   10 ClearActiveException\n"
        "   11 LdaSmi 7\n"
        "   13 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "   16 Jump 19\n"
        "   19 LdaGlobal c[1], module_global_read_ic[1]\n"
        "   22 Return\n"
        "Exception table:\n"
        "    3..7 -> 10\n"
        "Constant 0: \"ValueError\"\n"
        "Constant 1: \"result\"\n";
    std::string actual = bytecode_str_from_file(L"try:\n"
                                                L"    raise ValueError\n"
                                                L"except:\n"
                                                L"    result = 7\n"
                                                L"result\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, try_typed_except_checks_active_exception)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaGlobal c[0], module_global_read_ic[0]\n"
        "    6 RaiseUnwind\n"
        "    7 Jump 29\n"
        "   10 LdaGlobal c[1], module_global_read_ic[1]\n"
        "   13 ActiveExceptionIsInstance\n"
        "   14 JumpIfFalse operator_ic[0], 28\n"
        "   19 ClearActiveException\n"
        "   20 LdaSmi 7\n"
        "   22 StaGlobal c[2], module_global_mutation_ic[0]\n"
        "   25 Jump 29\n"
        "   28 ReraiseActiveException\n"
        "   29 LdaGlobal c[2], module_global_read_ic[2]\n"
        "   32 Return\n"
        "Exception table:\n"
        "    3..7 -> 10\n"
        "Constant 0: \"ValueError\"\n"
        "Constant 1: \"Exception\"\n"
        "Constant 2: \"result\"\n";
    std::string actual = bytecode_str_from_file(L"try:\n"
                                                L"    raise ValueError\n"
                                                L"except Exception:\n"
                                                L"    result = 7\n"
                                                L"result\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, bare_raise_in_handler_uses_saved_exception_register)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #2\n"
                           "    3 LdaGlobal c[0], module_global_read_ic[0]\n"
                           "    6 RaiseUnwind\n"
                           "    7 Jump 27\n"
                           "   10 LdaGlobal c[1], module_global_read_ic[1]\n"
                           "   13 ActiveExceptionIsInstance\n"
                           "   14 JumpIfFalse operator_ic[0], 26\n"
                           "   19 DrainActiveExceptionInto r0\n"
                           "   21 Ldar0\n"
                           "   22 RaiseUnwind\n"
                           "   23 Jump 27\n"
                           "   26 ReraiseActiveException\n"
                           "   27 Return\n"
                           "Exception table:\n"
                           "    3..7 -> 10\n"
                           "Constant 0: \"ValueError\"\n"
                           "Constant 1: \"Exception\"\n";
    std::string actual = bytecode_str_from_file(L"try:\n"
                                                L"    raise ValueError\n"
                                                L"except Exception:\n"
                                                L"    raise\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, non_bare_raise_in_handler_uses_saved_context_register)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #2\n"
                           "    3 LdaGlobal c[0], module_global_read_ic[0]\n"
                           "    6 RaiseUnwind\n"
                           "    7 Jump 30\n"
                           "   10 LdaGlobal c[1], module_global_read_ic[1]\n"
                           "   13 ActiveExceptionIsInstance\n"
                           "   14 JumpIfFalse operator_ic[0], 29\n"
                           "   19 DrainActiveExceptionInto r0\n"
                           "   21 LdaGlobal c[2], module_global_read_ic[2]\n"
                           "   24 RaiseUnwindWithContext r0\n"
                           "   26 Jump 30\n"
                           "   29 ReraiseActiveException\n"
                           "   30 Return\n"
                           "Exception table:\n"
                           "    3..7 -> 10\n"
                           "Constant 0: \"NameError\"\n"
                           "Constant 1: \"Exception\"\n"
                           "Constant 2: \"ValueError\"\n";
    std::string actual = bytecode_str_from_file(L"try:\n"
                                                L"    raise NameError\n"
                                                L"except Exception:\n"
                                                L"    raise ValueError\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, try_finally_emits_normal_and_exceptional_cleanup_paths)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #2\n"
        "    3 LdaSmi 1\n"
        "    5 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "    8 LdaSmi 2\n"
        "   10 StaGlobal c[0], module_global_mutation_ic[1]\n"
        "   13 Jump 25\n"
        "   16 DrainActiveExceptionInto r0\n"
        "   18 LdaSmi 2\n"
        "   20 StaGlobal c[0], module_global_mutation_ic[2]\n"
        "   23 Ldar0\n"
        "   24 RaiseUnwind\n"
        "   25 LdaGlobal c[0], module_global_read_ic[0]\n"
        "   28 Return\n"
        "Exception table:\n"
        "    3..8 -> 16\n"
        "Constant 0: \"result\"\n";
    std::string actual = bytecode_str_from_file(L"try:\n"
                                                L"    result = 1\n"
                                                L"finally:\n"
                                                L"    result = 2\n"
                                                L"result\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, except_as_without_bare_raise_drains_and_clears_local)
{
    std::string actual = bytecode_str_from_file(L"def f():\n"
                                                L"    try:\n"
                                                L"        raise NameError\n"
                                                L"    except NameError as e:\n"
                                                L"        pass\n");

    EXPECT_NE(std::string::npos, actual.find("DrainActiveExceptionInto r0\n"
                                             "   21 LdaNone\n"
                                             "   22 Star0\n"
                                             "   23 DelLocal r0"));
    EXPECT_NE(std::string::npos, actual.find("DrainActiveExceptionInto r1\n"
                                             "   30 LdaNone\n"
                                             "   31 Star0\n"
                                             "   32 DelLocal r0\n"
                                             "   34 Ldar1\n"
                                             "   35 RaiseUnwind"));
}

TEST(Codegen, except_as_with_bare_raise_keeps_hidden_original)
{
    std::string actual = bytecode_str_from_file(L"def f():\n"
                                                L"    try:\n"
                                                L"        raise NameError\n"
                                                L"    except NameError as e:\n"
                                                L"        e = TypeError\n"
                                                L"        raise\n");

    EXPECT_NE(std::string::npos, actual.find("DrainActiveExceptionInto r1\n"
                                             "   21 Ldar1\n"
                                             "   22 Star0"));
    EXPECT_NE(std::string::npos, actual.find("   27 Ldar1\n"
                                             "   28 RaiseUnwind"));
}

TEST(Codegen, bare_raise_outside_handler_is_runtime_reraise)
{
    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 RaiseBare\n"
                           "    4 Return\n";
    std::string actual = bytecode_str_from_file(L"raise\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, function_implicit_return_none)
{
    const wchar_t *test_case = L"def f():\n"
                               "    a = 1\n"
                               "f()\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #2\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 LdaGlobalTo c[1], module_global_read_ic[0], r0\n"
        "   12 CallPositional r0, {r0:0}, call_ic[0]\n"
        "   17 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 MovSmi r0, 1\n"
        "    6 LdaNone\n"
        "    7 Return\n"
        "\n"
        "Constant 1: \"f\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, class_definition_passes_hidden_name_and_bases_to_prepared_body)
{
    const wchar_t *test_case = L"class Cls:\n"
                               "    pass\n"
                               "Cls\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #4\n"
        "    3 LdaConstant c[2]\n"
        "    5 Star0\n"
        "    6 CreateTuple {r0:1}\n"
        "    9 Star1\n"
        "   10 LdaConstant c[1]\n"
        "   12 Star2\n"
        "   13 Mov r3, r1\n"
        "   16 CallPrepared c[0], r2, 2\n"
        "   20 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "   23 LdaGlobal c[1], module_global_read_ic[0]\n"
        "   26 Return\n"
        "Constant 0: Function: Code object:\n"
        "    0 Enter #0\n"
        "    3 BuildClass\n"
        "\n"
        "Constant 1: \"Cls\"\n"
        "Constant 2: <class object>\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, string_literal_constant_value)
{
    test::VmTestContext test_context;
    CodeObject *code_obj = test_context.compile_file(L"\"abc\"\n");

    ASSERT_EQ(size_t(1), code_obj->constant_table.size());
    EXPECT_STREQ(L"abc", string_as_wchar_t(TValue<String>::from_value_assumed(
                             code_obj->constant_table[0].value())));

    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaConstant c[0]\n"
                           "    5 Return\n"
                           "Constant 0: \"abc\"\n";
    EXPECT_EQ(expected, fmt::to_string(*code_obj));
}

TEST(Codegen, bytes_literal_constant_value)
{
    test::VmTestContext test_context;
    CodeObject *code_obj = test_context.compile_file(L"b\"abc\"\n");

    ASSERT_EQ(size_t(1), code_obj->constant_table.size());
    Value constant = code_obj->constant_table[0].value();
    ASSERT_TRUE(has_native_layout<Bytes>(constant));
    std::span<const uint8_t> view =
        bytes_view(TValue<Bytes>::from_value_assumed(constant));
    ASSERT_EQ(size_t(3), view.size());
    EXPECT_EQ(uint8_t('a'), view[0]);
    EXPECT_EQ(uint8_t('b'), view[1]);
    EXPECT_EQ(uint8_t('c'), view[2]);

    std::string expected = "Code object:\n"
                           "    0 Enter #0\n"
                           "    3 LdaConstant c[0]\n"
                           "    5 Return\n"
                           "Constant 0: b'abc'\n";
    EXPECT_EQ(expected, fmt::to_string(*code_obj));
}

TEST(Codegen, float_literal_constant_value)
{
    test::VmTestContext test_context;
    CodeObject *code_obj = test_context.compile_file(L"1.5\n");

    ASSERT_EQ(size_t(1), code_obj->constant_table.size());
    Value constant = code_obj->constant_table[0].value();
    ASSERT_TRUE(has_native_layout<Float>(constant));
    EXPECT_DOUBLE_EQ(1.5, constant.get_ptr<Float>()->value());
}

TEST(Codegen, attribute_load_uses_register_receiver)
{
    const wchar_t *test_case = L"def get(obj):\n"
                               "    return obj.value\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 LoadAttr p0, c[0], read_ic[0]\n"
        "    7 Return\n"
        "    8 LdaNone\n"
        "    9 Return\n"
        "Constant 0: \"value\"\n"
        "\n"
        "Constant 1: \"get\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, attribute_store_uses_register_receiver_and_accumulator_value)
{
    const wchar_t *test_case = L"def set(obj, value):\n"
                               "    obj.value = value\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 Ldar p1\n"
        "    5 StoreAttr p0, c[0], mutation_ic[0]\n"
        "    9 LdaNone\n"
        "   10 Return\n"
        "Constant 0: \"value\"\n"
        "\n"
        "Constant 1: \"set\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, annotated_attribute_store_uses_register_receiver)
{
    const wchar_t *test_case = L"def set(obj, value):\n"
                               "    obj.value: int = value\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 Ldar p1\n"
        "    5 StoreAttr p0, c[0], mutation_ic[0]\n"
        "    9 LdaNone\n"
        "   10 Return\n"
        "Constant 0: \"value\"\n"
        "\n"
        "Constant 1: \"set\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, attribute_delete_uses_register_receiver_and_mutation_cache)
{
    const wchar_t *test_case = L"def clear(obj):\n"
                               "    del obj.value\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 DelAttr p0, c[0], mutation_ic[0]\n"
        "    7 LdaNone\n"
        "    8 Return\n"
        "Constant 0: \"value\"\n"
        "\n"
        "Constant 1: \"clear\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, global_variable_delete_uses_binding_slot)
{
    const wchar_t *test_case = L"value = 1\n"
                               "del value\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 LdaSmi 1\n"
        "    5 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "    8 DelGlobal c[0]\n"
        "   10 Return\n"
        "Constant 0: \"value\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, direct_method_call_saves_pair_before_arguments)
{
    const wchar_t *test_case = L"def invoke(obj, value):\n"
                               "    return obj.method(value)\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #4\n"
        "    3 Mov r0, p0\n"
        "    6 LoadMethod r0, c[0], read_ic[0], r0\n"
        "   12 Mov r2, p1\n"
        "   15 CallMethodPositional {r0..r2}, call_ic[0]\n"
        "   19 Return\n"
        "   20 LdaNone\n"
        "   21 Return\n"
        "Constant 0: \"method\"\n"
        "\n"
        "Constant 1: \"invoke\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, nested_positional_methods_grow_from_saved_pairs)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"x.f(a, y.g(b, z.h(c, d)), e)\n");
    // Three saved pairs plus a, b, c and d at the innermost call.
    EXPECT_EQ(10u, code->n_temporaries);
    EXPECT_EQ(10, decode_instruction(*code, 0).operands()[0].value);
    std::string actual = fmt::to_string(*code);
    EXPECT_NE(std::string::npos, actual.find("CallMethodPositional {r6..r9}"));
    EXPECT_NE(std::string::npos, actual.find("CallMethodPositional {r3..r6}"));
    EXPECT_NE(std::string::npos, actual.find("CallMethodPositional {r0..r4}"));
    EXPECT_EQ(2u, context.compile_file(L"x.f()\n")->n_temporaries);
}

TEST(Codegen, direct_keyword_method_call_loads_pair_before_arguments)
{
    const wchar_t *test_case = L"def invoke(obj, value):\n"
                               "    return obj.method(value, scale=3)\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #4\n"
        "    3 Mov r0, p0\n"
        "    6 LoadMethod r0, c[0], read_ic[0], r0\n"
        "   12 Mov r2, p1\n"
        "   15 MovSmi r3, 3\n"
        "   18 CallMethodKeyword {r0..r2}, kw_values={r3:1}, kw=(\"scale\",), "
        "keyword_call_ic[0]\n"
        "   25 Return\n"
        "   26 LdaNone\n"
        "   27 Return\n"
        "Constant 0: \"method\"\n"
        "Constant 1: (\"scale\",)\n"
        "\n"
        "Constant 1: \"invoke\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, list_literal_uses_createlist_with_contiguous_register_range)
{
    const wchar_t *test_case = L"[1, 2, 4]\n";

    std::string expected = "Code object:\n"
                           "    0 Enter #4\n"
                           "    3 MovSmi r0, 1\n"
                           "    6 MovSmi r1, 2\n"
                           "    9 MovSmi r2, 4\n"
                           "   12 CreateList {r0..r2}\n"
                           "   15 Return\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, tuple_literal_uses_createtuple_with_contiguous_register_range)
{
    const wchar_t *test_case = L"1, 2, 4\n";

    std::string expected = "Code object:\n"
                           "    0 Enter #4\n"
                           "    3 MovSmi r0, 1\n"
                           "    6 MovSmi r1, 2\n"
                           "    9 MovSmi r2, 4\n"
                           "   12 CreateTuple {r0..r2}\n"
                           "   15 Return\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, parenthesized_tuple_literal_uses_createtuple)
{
    const wchar_t *test_case = L"(1, 2, 4)\n";

    std::string expected = "Code object:\n"
                           "    0 Enter #4\n"
                           "    3 MovSmi r0, 1\n"
                           "    6 MovSmi r1, 2\n"
                           "    9 MovSmi r2, 4\n"
                           "   12 CreateTuple {r0..r2}\n"
                           "   15 Return\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, empty_tuple_literal_uses_createtuple)
{
    const wchar_t *test_case = L"()\n";

    std::string expected = "Code object:\n"
                           "    0 Enter #2\n"
                           "    3 CreateTuple {r0:0}\n"
                           "    6 Return\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, dict_literal_uses_createdict_with_contiguous_register_pairs)
{
    const wchar_t *test_case = L"{1: 2, 4: 8}\n";

    std::string expected = "Code object:\n"
                           "    0 Enter #4\n"
                           "    3 MovSmi r0, 1\n"
                           "    6 MovSmi r1, 2\n"
                           "    9 MovSmi r2, 4\n"
                           "   12 MovSmi r3, 8\n"
                           "   15 CreateDict {r0..r3}\n"
                           "   18 Return\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, subscript_load_reads_present_key_from_register)
{
    test::VmTestContext test_context;
    const wchar_t *test_case = L"def get(obj, idx):\n"
                               L"    return obj[idx]\n";
    CodeObject *module_code = test_context.compile_file(test_case);
    CodeObject *function_code =
        module_code->constant_table[0].value().get_ptr<CodeObject>();
    ASSERT_EQ(1u, function_code->inline_caches.operator_caches.size());

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 GetItemFrom p0, p1, operator_ic[0]\n"
        "    7 Return\n"
        "    8 LdaNone\n"
        "    9 Return\n"
        "\n"
        "Constant 1: \"get\"\n";
    std::string actual = fmt::to_string(*module_code);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, subscript_load_builds_binary_slice_key)
{
    const wchar_t *test_case = L"def get(obj, stop):\n"
                               L"    return obj[:stop]\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 LdaNone\n"
        "    4 Star0\n"
        "    5 Ldar p1\n"
        "    7 CreateBinarySlice r0\n"
        "    9 GetItem p0, operator_ic[0]\n"
        "   12 Return\n"
        "   13 LdaNone\n"
        "   14 Return\n"
        "\n"
        "Constant 1: \"get\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, subscript_load_builds_ternary_slice_key)
{
    const wchar_t *test_case = L"def get(obj, start, stop, step):\n"
                               L"    return obj[start:stop:step]\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 Mov r0, p1\n"
        "    6 Mov r1, p2\n"
        "    9 Ldar p3\n"
        "   11 CreateTernarySlice r0, r1\n"
        "   14 GetItem p0, operator_ic[0]\n"
        "   17 Return\n"
        "   18 LdaNone\n"
        "   19 Return\n"
        "\n"
        "Constant 1: \"get\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, subscript_store_uses_receiver_value_regs_and_accumulator_key)
{
    const wchar_t *test_case = L"def set(obj, idx, value):\n"
                               L"    obj[idx] = value\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 Ldar p1\n"
        "    5 SetItem p0, p2, operator_ic[0]\n"
        "    9 LdaNone\n"
        "   10 Return\n"
        "\n"
        "Constant 1: \"set\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, slice_subscript_store_evaluates_rhs_before_slice_fields)
{
    const wchar_t *test_case = L"def assign(obj, start, stop, value):\n"
                               L"    obj[start():stop()] = value()\n";

    std::string actual = bytecode_str_from_file(test_case);
    size_t value_call = actual.find("CallPositional r0, {r0:0}");
    size_t start_call = actual.find("CallPositional r2, {r2:0}, call_ic[1]");
    size_t stop_call = actual.find("CallPositional r2, {r2:0}, call_ic[2]");
    size_t slice_create = actual.find("CreateBinarySlice");
    size_t set_item = actual.find("SetItem p0");

    ASSERT_NE(std::string::npos, value_call);
    ASSERT_NE(std::string::npos, start_call);
    ASSERT_NE(std::string::npos, stop_call);
    ASSERT_NE(std::string::npos, slice_create);
    ASSERT_NE(std::string::npos, set_item);
    EXPECT_LT(value_call, start_call);
    EXPECT_LT(start_call, stop_call);
    EXPECT_LT(stop_call, slice_create);
    EXPECT_LT(slice_create, set_item);
}

TEST(Codegen, subscript_delete_uses_receiver_reg_and_accumulator_key)
{
    const wchar_t *test_case = L"def clear(obj, idx):\n"
                               L"    del obj[idx]\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #0\n"
        "    3 Ldar p1\n"
        "    5 DelItem p0, operator_ic[0]\n"
        "    8 LdaNone\n"
        "    9 Return\n"
        "\n"
        "Constant 1: \"clear\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, subscript_augmented_assignment_evaluates_receiver_and_key_once)
{
    const wchar_t *test_case = L"def bump(obj, idx):\n"
                               L"    obj[idx] += 1\n";

    std::string expected =

        "Code object:\n"
        "    0 Enter #0\n"
        "    3 CreateFunction c[0]\n"
        "    5 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "    8 Return\n"
        "Constant 0: Code object:\n"
        "    0 Enter #2\n"
        "    3 GetItemFrom p0, p1, operator_ic[0]\n"
        "    7 InPlaceAddSmi 1, operator_ic[1]\n"
        "   11 Star0\n"
        "   12 Ldar p1\n"
        "   14 SetItem p0, r0, operator_ic[2]\n"
        "   18 LdaNone\n"
        "   19 Return\n"
        "\n"
        "Constant 1: \"bump\"\n";
    std::string actual = bytecode_str_from_file(test_case);

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, direct_range_for_loop_uses_specialized_fast_path_with_fallback)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #4\n"
        "    3 LdaSmi 0\n"
        "    5 StaGlobal c[0], module_global_mutation_ic[0]\n"
        "    8 LdaGlobalTo c[1], module_global_read_ic[0], r0\n"
        "   12 MovSmi r1, 3\n"
        "   15 ForPrepRange1 r0, 43\n"
        "   19 ForIterRange1 r0, 101\n"
        "   23 StaGlobal c[2], module_global_mutation_ic[1]\n"
        "   26 LdaGlobalTo c[0], module_global_read_ic[1], r3\n"
        "   30 LdaGlobal c[2], module_global_read_ic[2]\n"
        "   33 InPlaceAdd r3, operator_ic[0]\n"
        "   37 StaGlobal c[0], module_global_mutation_ic[2]\n"
        "   40 LoopJump 19\n"
        "   43 Mov r3, r1\n"
        "   46 CallPositional r0, {r3:1}, call_ic[0]\n"
        "   51 Star3\n"
        "   52 CallSpecialMethod0 r3, c[3], operator_ic[1], c[4], c[5]\n"
        "   58 Star2\n"
        "   59 Mov r3, r2\n"
        "   62 CallSpecialMethod0 r3, c[6], operator_ic[2], c[4], c[7]\n"
        "   68 StaGlobal c[2], module_global_mutation_ic[3]\n"
        "   71 LdaGlobalTo c[0], module_global_read_ic[3], r3\n"
        "   75 LdaGlobal c[2], module_global_read_ic[4]\n"
        "   78 InPlaceAdd r3, operator_ic[3]\n"
        "   82 StaGlobal c[0], module_global_mutation_ic[4]\n"
        "   85 LoopJump 59\n"
        "   88 LdaConstant c[8]\n"
        "   90 ActiveExceptionIsInstance\n"
        "   91 JumpIfFalse operator_ic[4], 100\n"
        "   96 ClearActiveException\n"
        "   97 Jump 101\n"
        "  100 ReraiseActiveException\n"
        "  101 LdaGlobal c[0], module_global_read_ic[5]\n"
        "  104 Return\n"
        "Exception table:\n"
        "    62..68 -> 88\n"
        "Constant 0: \"total\"\n"
        "Constant 1: \"range\"\n"
        "Constant 2: \"x\"\n"
        "Constant 3: \"__iter__\"\n"
        "Constant 4: <class TypeError>\n"
        "Constant 5: \"object is not iterable\"\n"
        "Constant 6: \"__next__\"\n"
        "Constant 7: \"object is not an iterator\"\n"
        "Constant 8: <class StopIteration>\n";
    std::string actual = bytecode_str_from_file(L"total = 0\n"
                                                "for x in range(3):\n"
                                                "    total += x\n"
                                                "total\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, local_augmented_assignment_in_loop_uses_dominating_binding)
{
    std::string actual = bytecode_str_from_file(L"def sum_range(n):\n"
                                                L"    acc = 0\n"
                                                L"    for i in range(n):\n"
                                                L"        acc += i\n"
                                                L"    return acc\n");

    EXPECT_NE(std::string::npos,
              actual.find("   22 Ldar1\n"
                          "   23 InPlaceAdd r0, operator_ic[0]\n"
                          "   27 Star0\n"));
    EXPECT_NE(std::string::npos, actual.find("    0 Enter #6"));
    EXPECT_EQ(std::string::npos, actual.find("LoadLocalChecked r0"));
}

TEST(Codegen, local_deleted_in_loop_still_uses_checked_load)
{
    std::string actual = bytecode_str_from_file(L"def read_after_delete(n):\n"
                                                L"    x = 1\n"
                                                L"    for i in range(n):\n"
                                                L"        x\n"
                                                L"        del x\n"
                                                L"    return 0\n");

    EXPECT_NE(std::string::npos, actual.find("LoadLocalChecked r0"));
}

TEST(Codegen, local_deleted_in_while_body_checks_next_condition_load)
{
    std::string actual = bytecode_str_from_file(L"def read_after_delete():\n"
                                                L"    x = 1\n"
                                                L"    while x:\n"
                                                L"        del x\n"
                                                L"    return 0\n");

    EXPECT_NE(std::string::npos, actual.find("LoadLocalChecked r0"));
}

TEST(Codegen, non_direct_for_loop_uses_generic_iterator_protocol_calls)
{
    std::string expected =

        "Code object:\n"
        "    0 Enter #2\n"
        "    3 LdaGlobalTo c[0], module_global_read_ic[0], r0\n"
        "    7 MovSmi r1, 3\n"
        "   10 CallPositional r0, {r1:1}, call_ic[0]\n"
        "   15 StaGlobal c[1], module_global_mutation_ic[0]\n"
        "   18 LdaGlobalTo c[1], module_global_read_ic[1], r1\n"
        "   22 CallSpecialMethod0 r1, c[2], operator_ic[0], c[3], c[4]\n"
        "   28 Star0\n"
        "   29 Mov r1, r0\n"
        "   32 CallSpecialMethod0 r1, c[5], operator_ic[1], c[3], c[6]\n"
        "   38 StaGlobal c[8], module_global_mutation_ic[1]\n"
        "   41 LdaGlobal c[8], module_global_read_ic[2]\n"
        "   44 LoopJump 29\n"
        "   47 LdaConstant c[7]\n"
        "   49 ActiveExceptionIsInstance\n"
        "   50 JumpIfFalse operator_ic[2], 59\n"
        "   55 ClearActiveException\n"
        "   56 Jump 60\n"
        "   59 ReraiseActiveException\n"
        "   60 Return\n"
        "Exception table:\n"
        "    32..38 -> 47\n"
        "Constant 0: \"range\"\n"
        "Constant 1: \"it\"\n"
        "Constant 2: \"__iter__\"\n"
        "Constant 3: <class TypeError>\n"
        "Constant 4: \"object is not iterable\"\n"
        "Constant 5: \"__next__\"\n"
        "Constant 6: \"object is not an iterator\"\n"
        "Constant 7: <class StopIteration>\n"
        "Constant 8: \"x\"\n";
    std::string actual = bytecode_str_from_file(L"it = range(3)\n"
                                                "for x in it:\n"
                                                "    x\n");

    EXPECT_EQ(expected, actual);
}

TEST(Codegen, trusted_clover_call_special_lowers_to_special_method_call)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def call_repr(obj):\n"
        L"    return __clover_call_special__(obj, \"__repr__\", TypeError, "
        L"\"missing repr\")\n");

    EXPECT_NE(std::string::npos, actual.find("CallSpecialMethod"));
    EXPECT_NE(std::string::npos, actual.find("\"__repr__\""));
    EXPECT_NE(std::string::npos, actual.find("<class TypeError>"));
    EXPECT_NE(std::string::npos, actual.find("\"missing repr\""));
}

TEST(Codegen, trusted_clover_call_special_encodes_arity_in_opcode)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def call0(obj):\n"
        L"    __clover_call_special__(obj, \"m0\", TypeError, \"missing\")\n"
        L"def call1(obj, a):\n"
        L"    __clover_call_special__(obj, \"m1\", TypeError, \"missing\", a)\n"
        L"def call2(obj, a, b):\n"
        L"    __clover_call_special__(obj, \"m2\", TypeError, \"missing\", a, "
        L"b)\n"
        L"def call3(obj, a, b, c):\n"
        L"    __clover_call_special__(obj, \"m3\", TypeError, \"missing\", a, "
        L"b, c)\n");

    EXPECT_NE(std::string::npos, actual.find("CallSpecialMethod0"));
    EXPECT_NE(std::string::npos, actual.find("CallSpecialMethod1"));
    EXPECT_NE(std::string::npos, actual.find("CallSpecialMethod2"));
    EXPECT_NE(std::string::npos, actual.find("CallSpecialMethod3"));
}

TEST(Codegen, trusted_clover_call_special_rejects_too_few_arguments)
{
    expect_trusted_builtin_compile_python_error(
        L"def call_repr(obj):\n"
        L"    return __clover_call_special__(obj, \"__repr__\", TypeError)\n",
        L"SyntaxError",
        L"__clover_call_special__ expects at least 4 arguments");
}

TEST(Codegen,
     trusted_clover_call_special_rejects_excess_arguments_before_narrowing)
{
    for(int count: {4, 256})
    {
        SCOPED_TRACE(count);
        std::wstring source = L"def call(obj):\n"
                              L"    return __clover_call_special__(obj, "
                              L"\"method\", TypeError, \"missing\"";
        for(int i = 0; i < count; ++i)
            source += L", 1";
        source += L")\n";
        expect_trusted_builtin_compile_python_error(
            source.c_str(), L"OverflowError",
            L"special method calls support at most 3 arguments");
    }
}

TEST(Codegen, trusted_clover_call_special_rejects_nonliteral_method_name)
{
    expect_trusted_builtin_compile_python_error(
        L"def call_repr(obj, name):\n"
        L"    return __clover_call_special__(obj, name, TypeError, "
        L"\"missing repr\")\n",
        L"SyntaxError",
        L"__clover_call_special__ method name must be a string literal");
}

TEST(Codegen, trusted_clover_call_special_rejects_nonclass_exception_type)
{
    expect_trusted_builtin_compile_python_error(
        L"def call_repr(obj):\n"
        L"    return __clover_call_special__(obj, \"__repr__\", missing, "
        L"\"missing repr\")\n",
        L"SyntaxError",
        L"__clover_call_special__ exception type must be a builtin class name");
}

TEST(Codegen, trusted_clover_call_special_rejects_nonliteral_missing_message)
{
    expect_trusted_builtin_compile_python_error(
        L"def call_repr(obj, message):\n"
        L"    return __clover_call_special__(obj, \"__repr__\", TypeError, "
        L"message)\n",
        L"SyntaxError",
        L"__clover_call_special__ missing-method message must be a string "
        L"literal");
}

TEST(Codegen, trusted_clover_unknown_helper_is_compile_error)
{
    expect_trusted_builtin_compile_python_error(
        L"def helper():\n"
        L"    return __clover_unknown__()\n",
        L"SyntaxError", L"unknown trusted __clover_* helper");
}

TEST(Codegen, user_clover_call_special_name_is_ordinary_call)
{
    std::string actual = bytecode_str_from_file(
        L"def call_repr(obj):\n"
        L"    return __clover_call_special__(obj, \"__repr__\", TypeError, "
        L"\"missing repr\")\n");

    EXPECT_EQ(std::string::npos, actual.find("CallSpecialMethod"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_globals_lowers_to_intrinsic)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def read_globals():\n"
        L"    return __clover_globals__()\n");

    EXPECT_NE(std::string::npos, actual.find("CallRuntimeIntrinsic0 Globals"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_globals_rejects_wrong_arity)
{
    expect_trusted_builtin_compile_python_error(
        L"def read_globals(value):\n"
        L"    return __clover_globals__(value)\n",
        L"SyntaxError", L"__clover_globals__ expects exactly 0 arguments");
}

TEST(Codegen, trusted_clover_globals_rejects_keyword_arguments)
{
    expect_trusted_builtin_compile_python_error(
        L"def read_globals():\n"
        L"    return __clover_globals__(bad=True)\n",
        L"SyntaxError",
        L"__clover_globals__ does not accept keyword arguments");
}

TEST(Codegen, user_clover_globals_name_is_ordinary_call)
{
    std::string actual =
        bytecode_str_from_file(L"def read_globals():\n"
                               L"    return __clover_globals__()\n");

    EXPECT_EQ(std::string::npos, actual.find("CallRuntimeIntrinsic0 Globals"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_locals_lowers_to_intrinsic)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def read_locals():\n"
        L"    return __clover_locals__()\n");

    EXPECT_NE(std::string::npos, actual.find("CallRuntimeIntrinsic0 Locals"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, user_clover_locals_name_is_ordinary_call)
{
    std::string actual =
        bytecode_str_from_file(L"def read_locals():\n"
                               L"    return __clover_locals__()\n");

    EXPECT_EQ(std::string::npos, actual.find("CallRuntimeIntrinsic0 Locals"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_sqrt_lowers_to_opcode)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def root(value):\n"
        L"    return __clover_sqrt__(value)\n");

    EXPECT_NE(std::string::npos, actual.find("Sqrt"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_sqrt_rejects_wrong_arity)
{
    expect_trusted_builtin_compile_python_error(
        L"def root():\n"
        L"    return __clover_sqrt__()\n",
        L"SyntaxError", L"__clover_sqrt__ expects exactly 1 argument");
}

TEST(Codegen, user_clover_sqrt_name_is_ordinary_call)
{
    std::string actual =
        bytecode_str_from_file(L"def root(value):\n"
                               L"    return __clover_sqrt__(value)\n");

    EXPECT_EQ(std::string::npos, actual.find("Sqrt"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_ternary_pow_lowers_to_opcode)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def powmod(a, b, modulo):\n"
        L"    return __clover_ternary_pow__(a, b, modulo)\n");

    EXPECT_NE(std::string::npos, actual.find("TernaryPow"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_ternary_pow_rejects_wrong_arity)
{
    expect_trusted_builtin_compile_python_error(
        L"def powmod(a, b):\n"
        L"    return __clover_ternary_pow__(a, b)\n",
        L"SyntaxError", L"__clover_ternary_pow__ expects exactly 3 arguments");
}

TEST(Codegen, trusted_clover_canonicalize_hash_lowers_to_opcode)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def canonicalize(value):\n"
        L"    return __clover_canonicalize_hash__(value)\n");

    EXPECT_NE(std::string::npos, actual.find("CanonicalizeHash"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_clover_canonicalize_hash_rejects_wrong_arity)
{
    expect_trusted_builtin_compile_python_error(
        L"def canonicalize():\n"
        L"    return __clover_canonicalize_hash__()\n",
        L"SyntaxError",
        L"__clover_canonicalize_hash__ expects exactly 1 argument");
}

TEST(Codegen, user_clover_canonicalize_hash_name_is_ordinary_call)
{
    std::string actual = bytecode_str_from_file(
        L"def canonicalize(value):\n"
        L"    return __clover_canonicalize_hash__(value)\n");

    EXPECT_EQ(std::string::npos, actual.find("CanonicalizeHash"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, user_clover_ternary_pow_name_is_ordinary_call)
{
    std::string actual =
        bytecode_str_from_file(L"def powmod(a, b, modulo):\n"
                               L"    return __clover_ternary_pow__(a, b, "
                               L"modulo)\n");

    EXPECT_EQ(std::string::npos, actual.find("TernaryPow"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, conditional_expression_uses_existing_branches)
{
    EXPECT_EQ("Code object:\n"
              "    0 Enter #0\n"
              "    3 LdaGlobal c[0], module_global_read_ic[0]\n"
              "    6 JumpIfFalse operator_ic[0], 16\n"
              "   11 LdaSmi 1\n"
              "   13 Jump 18\n"
              "   16 LdaSmi 2\n"
              "   18 Return\n"
              "Constant 0: \"flag\"\n",
              bytecode_str_from_file(L"1 if flag else 2\n"));
}

TEST(Codegen, operator_length_hint_uses_special_method_call)
{
    test::VmTestContext context;
    Value callable =
        context.run_file(L"import operator\noperator.length_hint\n");
    ASSERT_TRUE(has_native_layout<Function>(callable));
    Function *function = callable.get_ptr<Function>();
    std::string actual = fmt::to_string(*function->code_object.extract());
    EXPECT_NE(std::string::npos, actual.find("CallSpecialMethod0"));
    EXPECT_NE(std::string::npos, actual.find("__length_hint__"));
    EXPECT_EQ(std::string::npos, actual.find("__clover_call_special__"));
}

TEST(Codegen, trusted_list_builder_intrinsics_lower_to_opcodes)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def build(builder, item):\n"
        L"    __clover_list_append__(builder, item)\n"
        L"    return __clover_list_to_tuple__(builder)\n");
    EXPECT_NE(std::string::npos, actual.find("ListAppend"));
    EXPECT_NE(std::string::npos, actual.find("ListToTuple"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_list_builder_intrinsics_validate_arguments)
{
    expect_trusted_builtin_compile_python_error(
        L"__clover_list_append__([])\n", L"SyntaxError",
        L"__clover_list_append__ expects exactly 2 arguments");
    expect_trusted_builtin_compile_python_error(
        L"__clover_list_to_tuple__([], [])\n", L"SyntaxError",
        L"__clover_list_to_tuple__ expects exactly 1 argument");
    expect_trusted_builtin_compile_python_error(
        L"__clover_list_append__([], item=1)\n", L"SyntaxError",
        L"__clover_list_append__ does not accept keyword arguments");
}

TEST(Codegen, user_list_builder_intrinsic_names_are_ordinary_calls)
{
    std::string actual = bytecode_str_from_file(
        L"def build(builder, item):\n"
        L"    __clover_list_append__(builder, item)\n"
        L"    return __clover_list_to_tuple__(builder)\n");
    EXPECT_EQ(std::string::npos, actual.find("ListAppend"));
    EXPECT_EQ(std::string::npos, actual.find("ListToTuple"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_exact_container_conversions_lower_to_register_opcodes)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def convert(source):\n"
        L"    __clover_to_exact_tuple__(source)\n"
        L"    return __clover_to_exact_list__(source)\n");
    EXPECT_NE(std::string::npos, actual.find("ToExactTuple"));
    EXPECT_NE(std::string::npos, actual.find("ToExactList"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_exact_container_conversions_validate_arguments)
{
    expect_trusted_builtin_compile_python_error(
        L"__clover_to_exact_tuple__()\n", L"SyntaxError",
        L"__clover_to_exact_tuple__ expects exactly 1 argument");
    expect_trusted_builtin_compile_python_error(
        L"__clover_to_exact_list__([], [])\n", L"SyntaxError",
        L"__clover_to_exact_list__ expects exactly 1 argument");
    expect_trusted_builtin_compile_python_error(
        L"__clover_to_exact_list__(source=[])\n", L"SyntaxError",
        L"__clover_to_exact_list__ does not accept keyword arguments");
}

TEST(Codegen, user_exact_container_conversion_names_are_ordinary_calls)
{
    std::string actual = bytecode_str_from_file(
        L"def convert(source):\n"
        L"    __clover_to_exact_tuple__(source)\n"
        L"    return __clover_to_exact_list__(source)\n");
    EXPECT_EQ(std::string::npos, actual.find("ToExactTuple"));
    EXPECT_EQ(std::string::npos, actual.find("ToExactList"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_list_extend_lowers_to_opcode)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        L"def extend(builder, source):\n"
        L"    return __clover_list_extend__(builder, source)\n");
    EXPECT_NE(std::string::npos, actual.find("ListExtend"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_list_extend_validates_arguments)
{
    expect_trusted_builtin_compile_python_error(
        L"__clover_list_extend__([])\n", L"SyntaxError",
        L"__clover_list_extend__ expects exactly 2 arguments");
    expect_trusted_builtin_compile_python_error(
        L"__clover_list_extend__([], source=[])\n", L"SyntaxError",
        L"__clover_list_extend__ does not accept keyword arguments");
}

TEST(Codegen, user_list_extend_name_is_ordinary_call)
{
    std::string actual = bytecode_str_from_file(
        L"def extend(builder, source):\n"
        L"    return __clover_list_extend__(builder, source)\n");
    EXPECT_EQ(std::string::npos, actual.find("ListExtend"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_call_keywords_lower_to_opcodes)
{
    std::string actual = trusted_builtin_bytecode_str_from_file(
        LR"(def build(callable, source, later, value):
    builder = __clover_build_call_keywords__(callable, source)
    __clover_merge_call_keywords__(callable, builder, later)
    __clover_add_call_keyword__(callable, builder, 'name', value)
    return builder
)");
    EXPECT_NE(std::string::npos, actual.find("BuildCallKeywords"));
    EXPECT_NE(std::string::npos, actual.find("MergeCallKeywords"));
    EXPECT_NE(std::string::npos, actual.find("AddCallKeyword"));
    EXPECT_EQ(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, trusted_call_keywords_validate_arguments_and_constant_names)
{
    expect_trusted_builtin_compile_python_error(
        L"__clover_build_call_keywords__(None)\n", L"SyntaxError",
        L"__clover_build_call_keywords__ expects exactly 2 arguments");
    expect_trusted_builtin_compile_python_error(
        L"__clover_merge_call_keywords__(None, {}, source={})\n",
        L"SyntaxError",
        L"__clover_merge_call_keywords__ does not accept keyword arguments");
    expect_trusted_builtin_compile_python_error(
        L"__clover_add_call_keyword__(None, {}, name, 1)\n", L"SyntaxError",
        L"keyword name must be a string literal");
}

TEST(Codegen, user_call_keyword_intrinsic_names_are_ordinary_calls)
{
    std::string actual = bytecode_str_from_file(
        L"def build(source):\n"
        L"    __clover_build_call_keywords__(None, source)\n"
        L"    __clover_merge_call_keywords__(None, {}, source)\n"
        L"    __clover_add_call_keyword__(None, {}, 'name', 1)\n");
    EXPECT_EQ(std::string::npos, actual.find("BuildCallKeywords"));
    EXPECT_EQ(std::string::npos, actual.find("MergeCallKeywords"));
    EXPECT_EQ(std::string::npos, actual.find("AddCallKeyword"));
    EXPECT_NE(std::string::npos, actual.find("CallPositional"));
}

TEST(Codegen, expanded_calls_defer_lone_star_conversion_until_after_keywords)
{
    std::string code = bytecode_str_from_file(L"f(*source(), **keys())");
    size_t build = code.find("BuildCallKeywords");
    size_t convert = code.find("ToExactTuple");
    size_t call = code.find("CallExpanded");
    ASSERT_NE(std::string::npos, build);
    ASSERT_NE(std::string::npos, convert);
    ASSERT_NE(std::string::npos, call);
    EXPECT_LT(build, convert);
    EXPECT_LT(convert, call);
    EXPECT_EQ(std::string::npos, code.find("ListExtend"));
}

TEST(Codegen, mixed_expansion_finishes_positional_builder_before_keywords)
{
    std::string code = bytecode_str_from_file(L"f(1, *source(), key=value())");
    size_t append = code.find("ListAppend");
    size_t extend = code.find("ListExtend");
    size_t convert = code.find("ListToTuple");
    size_t keyword = code.find("AddCallKeyword");
    size_t call = code.find("CallExpanded");
    ASSERT_NE(std::string::npos, append);
    ASSERT_NE(std::string::npos, extend);
    ASSERT_NE(std::string::npos, convert);
    ASSERT_NE(std::string::npos, keyword);
    ASSERT_NE(std::string::npos, call);
    EXPECT_LT(append, extend);
    EXPECT_LT(extend, convert);
    EXPECT_LT(convert, keyword);
    EXPECT_LT(keyword, call);
}

TEST(Codegen, expanded_class_bases_are_explicitly_rejected)
{
    test::VmTestContext context;
    test::expect_compile_python_error(
        context, L"class C(*bases):\n    pass\n", L"SyntaxError",
        L"class keyword arguments are not implemented yet");
}

TEST(Codegen, trusted_intrinsics_still_reject_expanded_arguments)
{
    expect_trusted_builtin_compile_python_error(
        L"__clover_to_exact_tuple__(*args)", L"SyntaxError",
        L"__clover_to_exact_tuple__ does not accept keyword arguments");
}

TEST(Codegen, expanded_calls_keep_transport_adjacent)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"f(*source, **keys)");
    EXPECT_EQ(3u, code->n_temporaries);
    bool found = false;
    for(uint32_t pc = 0; pc < code->size();)
    {
        BytecodeInstruction instruction = decode_instruction(*code, pc);
        pc = instruction.next_pc_offset();
        if(instruction.semantic_opcode() != Bytecode::CallExpanded)
            continue;
        found = true;
        ASSERT_EQ(3u, instruction.operands().size());
        RegisterIndex callable = instruction.operands()[0].value;
        RegisterIndex containers = instruction.operands()[1].value;
        EXPECT_GT(callable, containers);
        ASSERT_EQ(3u, instruction.sources().size());
        EXPECT_EQ(containers, instruction.sources()[1].frame_offset);
        EXPECT_EQ(containers - 1, instruction.sources()[2].frame_offset);
        EXPECT_EQ(instruction.sources()[1].frame_offset - 1,
                  instruction.sources()[2].frame_offset);
    }
    EXPECT_TRUE(found);
}

TEST(Codegen, expression_assigned_operand_is_copied_before_later_evaluation)
{
    // Build the existing assignment-expression AST directly: parsing nested
    // assignment expressions is a separate implementation step.
    for(bool reassign_operand: {false, true})
    {
        SCOPED_TRACE(reassign_operand);
        test::ParsedFile parsed(L"def f(x, y):\n"
                                L"    return x + 2\n"
                                L"f(10, 0)\n");
        AstVector &ast = parsed.ast;
        int32_t binary_idx = -1;
        for(size_t idx = 0; idx < ast.size(); ++idx)
        {
            if(ast.kinds[idx] ==
               AstKind(AstNodeKind::EXPRESSION_BINARY, AstOperatorKind::ADD))
            {
                binary_idx = int32_t(idx);
                break;
            }
        }
        ASSERT_GE(binary_idx, 0);
        int32_t rhs_idx = ast.children[binary_idx][1];
        int32_t target_idx =
            ast.emplace_back(AstNodeKind::EXPRESSION_VARIABLE_REFERENCE, 0,
                             parsed.vm.get_or_create_interned_string_value(
                                 reassign_operand ? L"x" : L"y"));
        int32_t assign_idx = ast.emplace_back(AstNodeKind::EXPRESSION_ASSIGN, 0,
                                              target_idx, rhs_idx);
        ast.children[binary_idx][1] = assign_idx;

        auto code = codegen_module(
            parsed.vm.get_default_thread(), ast,
            parsed.vm.get_or_create_interned_string_value(L"<test>"));
        ASSERT_FALSE(code.has_exception());
        std::string bytecode = fmt::to_string(*code.value());
        if(reassign_operand)
        {
            size_t copy = bytecode.find("Mov r0, p0");
            size_t write = bytecode.find("Star p0");
            ASSERT_NE(std::string::npos, copy);
            ASSERT_NE(std::string::npos, write);
            EXPECT_LT(copy, write);
            EXPECT_NE(std::string::npos, bytecode.find("Add r0,"));
        }
        else
        {
            EXPECT_EQ(std::string::npos, bytecode.find("Mov "));
            EXPECT_NE(std::string::npos, bytecode.find("Add p0,"));
        }
        EXPECT_EQ(Value::from_smi(12),
                  parsed.vm.get_default_thread()->run_clovervm_code_object(
                      code.value()));
    }
}

TEST(Codegen, expression_assigned_local_is_copied_throughout_its_code_object)
{
    std::string bytecode = bytecode_str_from_file(L"def f(x, y):\n"
                                                  L"    return x + y\n"
                                                  L"    if x := 2:\n"
                                                  L"        pass\n");
    EXPECT_NE(std::string::npos, bytecode.find("Mov r0, p0"));
    EXPECT_NE(std::string::npos, bytecode.find("Add r0,"));
}

TEST(Codegen,
     nested_body_expression_assignment_does_not_disable_outer_borrowing)
{
    std::string bytecode = bytecode_str_from_file(L"def f(x, y):\n"
                                                  L"    def nested():\n"
                                                  L"        if x := 2:\n"
                                                  L"            pass\n"
                                                  L"    return x + y\n");
    EXPECT_NE(std::string::npos, bytecode.find("Add p0,"));
    EXPECT_EQ(std::string::npos, bytecode.find("Mov "));
}

TEST(Codegen, expression_assigned_nonparameter_local_is_copied)
{
    std::string bytecode = bytecode_str_from_file(L"def f(y):\n"
                                                  L"    x = 10\n"
                                                  L"    return x + y\n"
                                                  L"    if x := 2:\n"
                                                  L"        pass\n");
    EXPECT_NE(std::string::npos, bytecode.find("Mov r1, r0"));
    EXPECT_NE(std::string::npos, bytecode.find("Add r1,"));
}

TEST(Codegen, expression_assigned_global_does_not_disable_local_borrowing)
{
    std::string bytecode = bytecode_str_from_file(L"def f(x, y):\n"
                                                  L"    global value\n"
                                                  L"    if value := 2:\n"
                                                  L"        pass\n"
                                                  L"    return x + y\n");
    EXPECT_EQ(std::string::npos, bytecode.find("Mov "));
    EXPECT_NE(std::string::npos, bytecode.find("Add p0,"));
}

TEST(Codegen, expression_assigned_local_still_uses_direct_register_copy)
{
    std::string bytecode = bytecode_str_from_file(L"def f(x):\n"
                                                  L"    if x := 2:\n"
                                                  L"        pass\n"
                                                  L"    y = x\n"
                                                  L"    return y\n");
    EXPECT_NE(std::string::npos, bytecode.find("Mov r0, p0"));
    EXPECT_EQ(std::string::npos, bytecode.find("Ldar p0"));
}

TEST(Codegen, normal_joins_clear_maybe_bound_entry_storage_without_later_reads)
{
    const wchar_t *sources[] = {
        L"def f(flag):\n    if flag:\n        x = 1\n    return None\n",
        (L"def f(flag):\n    if flag == 1:\n        x = 1\n"
         L"    elif flag == 2:\n        x = 2\n    return None\n"),
        L"def f(flag):\n    (x := 1) if flag else 0\n    return None\n",
        L"def f(flag):\n    flag and (x := 1)\n    return None\n",
        L"def f(flag):\n    flag or (x := 1)\n    return None\n",
        L"def f(flag):\n    flag < 1 < (x := 2)\n    return None\n",
    };
    for(const wchar_t *source: sources)
    {
        SCOPED_TRACE(source);
        std::string actual = bytecode_str_from_file(source);
        // Enter owns entry initialization even when no Python read follows.
        EXPECT_NE(std::string::npos, actual.find("    0 Enter #"));
    }
}

TEST(Codegen, loop_mixed_storage_is_cleared_only_in_the_prologue)
{
    struct Case
    {
        const wchar_t *source;
        size_t minimum_locals;
    };
    const Case cases[] = {
        {L"def f(flag):\n    while flag:\n        x = 1\n"
         L"    return None\n",
         1},
        {L"def f(flag):\n    while flag:\n        x = 1\n"
         L"        continue\n    return None\n",
         1},
        {L"def f(flag):\n    while flag:\n        x = 1\n"
         L"        break\n    return None\n",
         1},
        {L"def f(next_value):\n    while (x := next_value()):\n"
         L"        y = x\n    return None\n",
         2},
        {L"def f(items):\n    for item in items:\n        pass\n"
         L"    return None\n",
         1},
        {L"def f(items):\n    for item in items:\n        x = item\n"
         L"    return None\n",
         2},
        {L"def f(items):\n    for outer in items:\n"
         L"        for inner in items:\n            value = inner\n"
         L"    return None\n",
         3},
        {L"def f(flag):\n    while flag:\n        break\n"
         L"    else:\n        x = 1\n    return None\n",
         1},
        {L"def f(item, items):\n    for item in items:\n        break\n"
         L"    else:\n        x = 1\n    return None\n",
         1},
        {L"def f(flag):\n    while flag:\n        x = 1\n"
         L"        del x\n        break\n    return None\n",
         1},
    };
    for(const Case &test_case: cases)
    {
        SCOPED_TRACE(test_case.source);
        test::VmTestContext context;
        CodeObject *module = context.compile_file(test_case.source);
        CodeObject *function =
            module->constant_table[0].value().get_ptr<CodeObject>();
        auto enter = decode_instruction(*function, 0);
        ASSERT_EQ(Bytecode::Enter, enter.encoded_opcode());
        EXPECT_EQ(0, enter.operands()[0].value & 1);
        EXPECT_GE(enter.operands()[0].value, test_case.minimum_locals);
    }
}

TEST(Codegen, loop_entry_clears_preserve_unbound_checks)
{
    const wchar_t *sources[] = {
        L"def f(flag):\n    while flag:\n        x = 1\n"
        L"        break\n    return x\n",
        L"def f(items):\n    for x in items:\n        pass\n    return x\n",
        L"def f(flag):\n    while flag:\n        x = 1\n"
        L"        del x\n        break\n    return x\n",
    };
    for(const wchar_t *source: sources)
    {
        SCOPED_TRACE(source);
        std::string actual = bytecode_str_from_file(source);
        EXPECT_NE(std::string::npos, actual.find("    0 Enter #"));
        EXPECT_NE(std::string::npos, actual.find("LoadLocalChecked r0"));
    }
}

TEST(Codegen, deleting_a_parameter_keeps_checks_without_clearing_its_argument)
{
    std::string actual = bytecode_str_from_file(
        L"def f(x, flag):\n    if flag:\n        del x\n    return x\n");
    EXPECT_NE(std::string::npos, actual.find("LoadLocalChecked p0"));
}

TEST(Codegen, gc_entry_clear_does_not_make_a_local_semantically_bound)
{
    std::string actual = bytecode_str_from_file(
        L"def f(flag):\n    if flag:\n        x = 1\n    return x\n");
    EXPECT_NE(std::string::npos, actual.find("    0 Enter #"));
    EXPECT_NE(std::string::npos, actual.find("LoadLocalChecked r0"));
}

TEST(Codegen, walrus_skipped_paths_require_checked_local_loads)
{
    const wchar_t *sources[] = {
        L"def f(flag):\n    flag and (x := 1)\n    return x\n",
        L"def f(flag):\n    flag or (x := 1)\n    return x\n",
        L"def f(flag):\n    flag < 1 < (x := 2)\n    return x\n",
    };
    for(const wchar_t *source: sources)
    {
        std::string actual = bytecode_str_from_file(source);
        EXPECT_NE(std::string::npos, actual.find("LoadLocalChecked r0"));
    }
}

TEST(Codegen, sibling_scopes_share_ast_indexed_access_annotations)
{
    constexpr size_t sibling_count = 512;
    std::wstring source;
    for(size_t i = 0; i < sibling_count; ++i)
    {
        source += L"def f" + std::to_wstring(i) +
                  L"(arg=seed):\n    local = arg\n    return local\n";
    }
    test::ParsedFile parsed(source.c_str());
    auto analysis =
        analyze_compilation_scopes(parsed.vm.get_default_thread(), parsed.ast);
    ASSERT_TRUE(analysis.has_value());
    const CompilationScopeAnalysis &result = analysis.value();
    EXPECT_EQ(sibling_count + 1, result.scopes_by_body.size());
    EXPECT_EQ(parsed.ast.size(), result.loads.size());
    EXPECT_EQ(parsed.ast.size(), result.stores.size());
    EXPECT_EQ(parsed.ast.size(), result.deletes.size());
    const AstChildren &siblings = parsed.ast.children[parsed.ast.root_node];
    for(int32_t definition_idx: siblings)
    {
        const AstChildren &definition = parsed.ast.children[definition_idx];
        int32_t parameter_group = parsed.ast.children[definition[0]][1];
        int32_t parameter_idx = parsed.ast.children[parameter_group][0];
        int32_t default_idx = parsed.ast.children[parameter_idx][0];
        ASSERT_TRUE(result.loads[default_idx].has_value());
        EXPECT_TRUE(result.loads[default_idx]->scope == BindingScope::Global);

        int32_t return_stmt = parsed.ast.children[definition[1]][1];
        int32_t return_read = parsed.ast.children[return_stmt][0];
        ASSERT_TRUE(result.loads[return_read].has_value());
        EXPECT_TRUE(result.loads[return_read]->scope == BindingScope::Local);
    }
}

TEST(Codegen, walrus_in_defaults_and_bases_marks_enclosing_local_slots)
{
    const wchar_t *sources[] = {
        L"def f(x, y):\n"
        L"    def nested(value=(x := 1)): pass\n"
        L"    return x + y\n",
        L"def f(x, y):\n"
        L"    class C(x := object): pass\n"
        L"    return x + y\n",
    };
    for(const wchar_t *source: sources)
    {
        std::string actual = bytecode_str_from_file(source);
        EXPECT_NE(std::string::npos, actual.find("Mov r1, p0"));
        EXPECT_NE(std::string::npos, actual.find("Add r1,"));
    }
}

TEST(Codegen, nested_walrus_counts_as_assignment_before_global_declaration)
{
    const wchar_t *sources[] = {
        L"def f():\n    print((x := 1))\n    global x\n",
        L"def f():\n    def nested(value=(x := 1)): pass\n    global x\n",
        L"def f():\n    class C(x := object): pass\n    global x\n",
    };
    for(const wchar_t *source: sources)
    {
        test::VmTestContext context;
        test::expect_compile_python_error(
            context, source, L"SyntaxError",
            L"name is assigned to before global declaration");
    }
}

TEST(Codegen, expanded_methods_use_saved_pair_with_adjacent_transport)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"obj.method(*source, **keys)");
    EXPECT_EQ(4u, code->n_temporaries);
    std::optional<RegisterIndex> pair;
    bool found_call = false;
    BytecodeDecoder decoder(*code);
    for(const auto &block: decoder.blocks())
    {
        for(const auto &instruction: block.instructions())
        {
            EXPECT_NE(Bytecode::CallExpanded, instruction.semantic_opcode());
            if(instruction.semantic_opcode() == Bytecode::LoadMethod)
            {
                pair = instruction.operands()[3].value;
                EXPECT_NE(nullptr, instruction.attribute_read_cache());
                EXPECT_TRUE(instruction.continuation_pc_offset().has_value());
            }
            if(instruction.semantic_opcode() != Bytecode::CallMethodExpanded)
                continue;
            found_call = true;
            ASSERT_TRUE(pair.has_value());
            ASSERT_EQ(3u, instruction.operands().size());
            EXPECT_EQ(4u,
                      instruction.next_pc_offset() - instruction.pc_offset());
            EXPECT_EQ(*pair, instruction.operands()[0].value);
            EXPECT_EQ(BytecodeOperandKind::ExpandedCallCache,
                      instruction.operands()[2].kind);
            RegisterIndex containers = instruction.operands()[1].value;
            EXPECT_GT(*pair - 1, containers);
            ASSERT_EQ(4u, instruction.sources().size());
            EXPECT_EQ(containers, instruction.sources()[2].frame_offset);
            EXPECT_EQ(containers - 1, instruction.sources()[3].frame_offset);
            EXPECT_NE(nullptr, instruction.expanded_call_cache());
        }
    }
    EXPECT_TRUE(found_call);
}
