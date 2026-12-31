#include "object_model/function.h"
#include "test_helpers.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    struct PythonSourceFile
    {
        std::filesystem::path path;
    };

    void PrintTo(const PythonSourceFile &file, std::ostream *out)
    {
        *out << file.path.string();
    }

    std::wstring read_source_file(const std::filesystem::path &path)
    {
        std::ifstream stream(path);
        if(!stream)
        {
            throw std::runtime_error("Could not open Python source file: " +
                                     path.string());
        }

        std::ostringstream buffer;
        buffer << stream.rdbuf();
        std::string bytes = buffer.str();
        return std::wstring(bytes.begin(), bytes.end());
    }

    std::vector<PythonSourceFile> python_source_files()
    {
        std::vector<PythonSourceFile> files;
        std::filesystem::path root("tests/python");
        for(const std::filesystem::directory_entry &entry:
            std::filesystem::directory_iterator(root))
        {
            if(entry.is_regular_file() && entry.path().extension() == ".py")
            {
                files.push_back({entry.path()});
            }
        }
        std::sort(
            files.begin(), files.end(),
            [](const PythonSourceFile &left, const PythonSourceFile &right) {
                return left.path.string() < right.path.string();
            });
        return files;
    }

    std::string
    source_file_test_name(const testing::TestParamInfo<PythonSourceFile> &info)
    {
        std::string name = info.param.path.stem().string();
        for(char &ch: name)
        {
            if(!std::isalnum(static_cast<unsigned char>(ch)))
            {
                ch = '_';
            }
        }
        return name;
    }

    class PythonSourceFileTest : public testing::TestWithParam<PythonSourceFile>
    {
    };

    // Full-fixture forced-reclamation replays belong to the heavy partition.
    class HeavyTupleSubclassReclamationTest
        : public testing::TestWithParam<PythonSourceFile>
    {
    };
}  // namespace

TEST_P(PythonSourceFileTest, RunsSelfCheckingSource)
{
    std::wstring source = read_source_file(GetParam().path);
    cl::test::FileRunner runner(source.c_str());
    EXPECT_FALSE(runner.return_value.is_exception_marker())
        << "self-checking Python source raised an exception";
}

TEST(HeavyPythonSourceFiles,
     StringPercentCallbacksSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/str_percent_format_callbacks.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, RoundSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/round_builtin.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(PythonSourceFiles, RoundStoredPrecisionLimits)
{
    cl::test::VmTestContext context;
    EXPECT_FALSE(context
                     .run_file(LR"(
class CustomIndex:
    def __index__(self):
        raise AssertionError("custom __index__ must not run")

for number in (1, 1.0):
    try:
        round(number, CustomIndex())
    except TypeError:
        pass
    else:
        raise AssertionError("expected TypeError")

assert round(1, -(10**80)) == 0
assert round(-(10**90), -80) == -(10**90)
)")
                     .is_exception_marker());
}

TEST(HeavyPythonSourceFiles, LoggingCallbacksSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_logging_callbacks.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     LoggingFileHandlerSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_logging_file_handler.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, SequenceContainsSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/sequence_contains.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     ListSliceAssignmentSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/list_slice_assignment.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     AugmentedArithmeticSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/augmented_arithmetic.py",
                           "tests/python/augmented_arithmetic_protocol.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, FloatPowerSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/float_power.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, BoundMethodSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_bound_method.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, PrintSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_print_builtin.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, PathParentsSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_pathlib_parents.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, ArgumentParsingSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_argparse.py",
                           "tests/python/test_argparse_callbacks.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, CallableDescriptorMutationSurvivesReclamation)
{
    std::wstring source =
        read_source_file("tests/python/callable_descriptor_mutation.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, DescriptorCallableCompositionSurvivesReclamation)
{
    std::wstring source =
        read_source_file("tests/python/descriptor_callable_composition.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, MembershipIteratorFallbackSurvivesReclamation)
{
    std::wstring source = read_source_file(
        "tests/python/membership_iterator_binding_fallback.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, GenericContainsHooksSurviveReclamation)
{
    std::wstring source =
        read_source_file("tests/python/generic_contains_hooks.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, GenericTruthinessHooksSurviveReclamation)
{
    std::wstring source =
        read_source_file("tests/python/generic_truthiness_hooks.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, CsvSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_csv.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, CollectionsDequeSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_collections_deque.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     StatisticsQuantilesSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/test_statistics_quantiles.py",
         "tests/python/test_statistics_quantiles_callbacks.py",
         "tests/python/test_statistics_sorting.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles,
     StatisticsGeometricMeanSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/test_statistics_geometric_mean.py",
         "tests/python/test_statistics_geometric_callbacks.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, StatisticsSpreadSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_statistics_spread.py",
                           "tests/python/test_statistics_spread_payloads.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, StatisticsFmeanSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_statistics_fmean.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     StatisticsMedianGroupedSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_statistics_median_grouped.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     StatisticsCorrelationSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_statistics_correlation.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     StatisticsCovarianceSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_statistics_covariance.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, FloatIntegerRatioSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/float_as_integer_ratio.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, MathLogAndIsnanSurviveEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_math_log_integers.py",
                           "tests/python/test_math_isnan_conversion.py",
                           "tests/python/test_math_payload_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, SequenceRepeatSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/sequence_repeat.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, OperatorInplaceSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_operator_inplace.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, OperatorCallbacksSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/operator_descriptor_callbacks.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, OperatorGettersSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_operator_getters.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     UrlPercentConversionSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_urllib_percent.py",
                           "tests/python/test_urllib_percent_callbacks.py",
                           "tests/python/test_urllib_percent_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, UrlSplitSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_urllib_split.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, HtmlSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_html.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, ConfigParserSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_configparser.py",
                           "tests/python/test_configparser_callbacks.py",
                           "tests/python/test_configparser_interpolation.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, TomllibSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_tomllib.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     UnittestClassAttributeSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/test_unittest_class_attribute_outcomes.py",
         "tests/python/test_unittest_class_attribute_messages.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, UnittestCleanupsSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_unittest_cleanups.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, UnittestSkipsSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_unittest_skips.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     UnittestSequenceEqualSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_unittest_sequence_equal.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, RandomSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_random.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, BinasciiHexSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_binascii_hex.py",
                           "tests/python/test_binascii_hex_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, StringPaddingSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/string_padding.py",
                           "tests/python/string_padding_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, BinaryPaddingSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/binary_padding.py",
                           "tests/python/binary_padding_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, BinaryCaseSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/binary_case.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, BinaryHexSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/binary_hex.py", "tests/python/binary_hex_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, IntToBytesSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/int_to_bytes.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, IntFromBytesSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/int_from_bytes.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, StructSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_struct.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(PythonSourceFiles, IntFromBytesKeepsTaggedIntegerBoundaries)
{
    cl::test::VmTestContext context;
    for(const wchar_t *source: {
            LR"(int.from_bytes(b"\xfc\x00\x00\x00\x00\x00\x00\x00", signed=True))",
            LR"(int.from_bytes(b"\x03\xff\xff\xff\xff\xff\xff\xff"))",
        })
    {
        EXPECT_TRUE(context.run_file(source).is_smi());
    }
    for(const wchar_t *source: {
            LR"(int.from_bytes(b"\xfb\xff\xff\xff\xff\xff\xff\xff", signed=True))",
            LR"(int.from_bytes(b"\x04\x00\x00\x00\x00\x00\x00\x00"))",
        })
    {
        EXPECT_TRUE(context.run_file(source).is_ptr());
    }
}

TEST(HeavyPythonSourceFiles, BytesSplittingSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/bytes_split.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     StringSeparatorSearchSurvivesEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/string_separator_search.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, BytesJoinSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/bytes_join.py", "tests/python/bytes_join_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, StringJoinSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/str_join.py", "tests/python/str_join_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles,
     IntegerBaseFormattingSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/builtin_int_bases.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, HeapqMergeSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/heapq_merge.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, JsonDecoderSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_json_decoder.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, DifflibCallbacksSurviveEverySafepointReclamation)
{
    std::wstring source =
        read_source_file("tests/python/test_difflib_callbacks.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, ZlibSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_zlib.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, GzipSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_gzip.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, ZipFileSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_zipfile.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, BinasciiCRCSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_binascii_crc.py",
                           "tests/python/test_binascii_crc_limits.py"})
    {
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker())
            << path;
    }
}

TEST(HeavyPythonSourceFiles, Base64BytearraySurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_base64_bytearray.py",
                           "tests/python/test_base64_bytearray_mutation.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, Ascii85SurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_ascii85_module.py",
                           "tests/python/test_ascii85_errors.py",
                           "tests/python/test_ascii85_callbacks.py",
                           "tests/python/test_ascii85_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, Base85SurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/test_base85_module.py",
                           "tests/python/test_base85_errors.py",
                           "tests/python/test_base85_callbacks.py",
                           "tests/python/test_base85_limits.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles,
     ItertoolsExpansionSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/itertools_selection.py",
         "tests/python/itertools_pairwise.py",
         "tests/python/itertools_cycle.py", "tests/python/itertools_count.py",
         "tests/python/itertools_count_mixed_numbers.py",
         "tests/python/itertools_count_reentry.py",
         "tests/python/itertools_accumulate.py",
         "tests/python/itertools_batched.py",
         "tests/python/itertools_zip_longest.py",
         "tests/python/itertools_groupby.py",
         "tests/python/itertools_product.py",
         "tests/python/itertools_combinatorial.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker())
            << "itertools state must stay rooted across input and callbacks";
    }
}

TEST(HeavyPythonSourceFiles, ItertoolsTeeSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/itertools_tee.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, IntTrueDivisionSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/int_true_division.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, FileIOSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/file_io.py", "tests/python/file_io_subclasses.py",
         "tests/python/file_io_readinto.py", "tests/python/test_io_open.py"})
    {
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, TempfileSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_tempfile.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, IOBaseSurvivesEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/io_base.py", "tests/python/io_context_exit.py",
         "tests/python/io_capability_checks.py"})
    {
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, BytesIOSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_bytesio.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles, RawIOReadsSurviveEverySafepointReclamation)
{
    for(const char *path:
        {"tests/python/rawio_read.py", "tests/python/rawio_read_validation.py",
         "tests/python/rawio_read_callbacks.py",
         "tests/python/rawio_readall.py",
         "tests/python/rawio_readall_errors.py",
         "tests/python/rawio_read_resized_buffer.py",
         "tests/python/file_io_readall.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, BufferedIOBaseSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/buffered_io_base.py",
                           "tests/python/buffered_io_readinto.py",
                           "tests/python/buffered_io_mro.py",
                           "tests/python/buffered_io_properties.py",
                           "tests/python/buffered_io_resized_buffer.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, BufferedReaderSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/buffered_reader.py",
                           "tests/python/buffered_reader_nonblocking.py",
                           "tests/python/buffered_reader_position.py",
                           "tests/python/buffered_reader_callbacks.py",
                           "tests/python/buffered_reader_errors.py",
                           "tests/python/buffered_reader_reinitialize.py",
                           "tests/python/buffered_reader_lifecycle.py",
                           "tests/python/buffered_reader_reentry.py",
                           "tests/python/buffered_reader_mixed.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyPythonSourceFiles, BufferedWriterSurvivesEverySafepointReclamation)
{
    for(const char *path: {"tests/python/buffered_writer.py",
                           "tests/python/buffered_writer_nonblocking.py",
                           "tests/python/buffered_writer_zero.py",
                           "tests/python/buffered_writer_callbacks.py",
                           "tests/python/buffered_writer_position.py",
                           "tests/python/buffered_writer_lifecycle.py",
                           "tests/python/buffered_writer_reentry.py",
                           "tests/python/buffered_writer_mixed.py",
                           "tests/python/buffered_writer_boundaries.py",
                           "tests/python/buffered_writer_reinitialize.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyTextCodecReclamation, OneShotConversionAndErrors)
{
    for(const char *path:
        {"tests/python/text_codec.py", "tests/python/text_codec_errors.py",
         "tests/python/text_codec_calls.py",
         "tests/python/text_codec_options.py",
         "tests/python/text_codec_boundaries.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyUnicodeErrorReclamation, ConstructorAndOverflowAttributes)
{
    for(const char *path: {"tests/python/unicode_error.py",
                           "tests/python/unicode_error_attributes.py",
                           "tests/python/unicode_error_callbacks.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST(HeavyOSErrorReclamation, ConstructorAndLatentAttributes)
{
    for(const char *path:
        {"tests/python/os_error.py", "tests/python/os_error_latent.py",
         "tests/python/os_error_presence.py",
         "tests/python/os_error_callbacks.py",
         "tests/python/os_error_progress.py",
         "tests/python/os_errno_bridge.py"})
    {
        SCOPED_TRACE(path);
        std::wstring source = read_source_file(path);
        cl::test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    }
}

TEST_P(HeavyTupleSubclassReclamationTest, RunsSelfCheckingSource)
{
    std::wstring source = read_source_file(GetParam().path);
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker())
        << "tuple integration source raised during forced reclamation";
}

INSTANTIATE_TEST_SUITE_P(
    TupleIntegrationFiles, HeavyTupleSubclassReclamationTest,
    testing::Values(
        PythonSourceFile{"tests/python/test_json_tuple_rows.py"},
        PythonSourceFile{"tests/python/tuple_subclass_integration.py"},
        PythonSourceFile{"tests/python/tuple_hash.py"},
        PythonSourceFile{"tests/python/tuple_hash_callbacks.py"},
        PythonSourceFile{"tests/python/sequence_ordering_subclasses.py"}),
    source_file_test_name);

INSTANTIATE_TEST_SUITE_P(SelfCheckingPythonFiles, PythonSourceFileTest,
                         testing::ValuesIn(python_source_files()),
                         source_file_test_name);

TEST(HeavyPythonSourceFiles, LineTabSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/line_tab_methods.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    ASSERT_FALSE(context.run_file(source.c_str()).is_exception_marker());
    // Record actual wrapper tiering coverage, rather than inferring it from
    // the build option or the repeated-call count. Publication alone does not
    // imply that every operation runs without interpreter side exits.
    cl::ClassObject *classes[] = {context.vm().str_class(),
                                  context.vm().bytes_class(),
                                  context.vm().bytearray_class()};
    const char *properties[] = {"str_splitlines_tier", "bytes_splitlines_tier",
                                "bytearray_splitlines_tier"};
    auto name = context.vm().get_or_create_interned_string_value(L"splitlines");
    for(size_t i = 0; i < std::size(classes); ++i)
    {
        cl::Value function = classes[i]->get_own_property(name);
        ASSERT_TRUE(cl::has_native_layout<cl::Function>(function));
        auto *code = function.get_ptr<cl::Function>()->code_object.extract();
        RecordProperty(properties[i], code->get_jit_code() != nullptr
                                          ? "published"
                                          : "interpreted");
    }
}

TEST(HeavyPythonSourceFiles, WeakRefSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_weakref.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}

TEST(HeavyPythonSourceFiles,
     ExplicitCollectionSurvivesEverySafepointReclamation)
{
    std::wstring source = read_source_file("tests/python/test_gc.py");
    cl::test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(source.c_str()).is_exception_marker());
}
