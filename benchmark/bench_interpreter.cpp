#include <benchmark/benchmark.h>

#include "builtin_types/unicode.h"
#include "bytecode/code_object.h"
#include "compiler/parser.h"
#include "cpp_benchmarks.h"
#include "memory/root.h"
#include "object_model/function.h"
#include "object_model/value.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <sys/wait.h>
#include <type_traits>
#include <unistd.h>
#include <unordered_map>

namespace
{
    using namespace cl;

    struct BenchmarkCase
    {
        int64_t (*run)(int64_t);
        int64_t (*items)(int64_t);
    };

    BenchmarkCase get_benchmark_case(const char *relative_path)
    {
        static const std::unordered_map<std::string, BenchmarkCase> cases = {
            {"benchmark/recursive_fib.py",
             {benchmark_cpp::recursive_fib_run,
              benchmark_cpp::recursive_fib_items}},
            {"benchmark/iterative_fib.py",
             {benchmark_cpp::iterative_fib_run,
              benchmark_cpp::iterative_fib_items}},
            {"benchmark/mandelbrot.py",
             {benchmark_cpp::mandelbrot_run, benchmark_cpp::mandelbrot_items}},
            {"benchmark/str_constructor_int.py",
             {benchmark_cpp::str_constructor_int_run,
              benchmark_cpp::str_constructor_int_items}},
            {"benchmark/str_constructor_string.py",
             {benchmark_cpp::str_constructor_string_run,
              benchmark_cpp::str_constructor_string_items}},
            {"benchmark/float_constructor_float.py",
             {benchmark_cpp::float_constructor_float_run,
              benchmark_cpp::float_constructor_float_items}},
            {"benchmark/float_constructor_int.py",
             {benchmark_cpp::float_constructor_int_run,
              benchmark_cpp::float_constructor_int_items}},
            {"benchmark/float_constructor_string.py",
             {benchmark_cpp::float_constructor_string_run,
              benchmark_cpp::float_constructor_string_items}},
            {"benchmark/int_constructor_int.py",
             {benchmark_cpp::int_constructor_int_run,
              benchmark_cpp::int_constructor_int_items}},
            {"benchmark/int_constructor_string.py",
             {benchmark_cpp::int_constructor_string_run,
              benchmark_cpp::int_constructor_string_items}},
            {"benchmark/while_loop.py",
             {benchmark_cpp::while_loop_run, benchmark_cpp::while_loop_items}},
            {"benchmark/for_loop.py",
             {benchmark_cpp::for_loop_run, benchmark_cpp::for_loop_items}},
            {"benchmark/getitem_list.py",
             {benchmark_cpp::getitem_list_run,
              benchmark_cpp::getitem_list_items}},
            {"benchmark/getitem_tuple.py",
             {benchmark_cpp::getitem_tuple_run,
              benchmark_cpp::getitem_tuple_items}},
            {"benchmark/getitem_dict.py",
             {benchmark_cpp::getitem_dict_run,
              benchmark_cpp::getitem_dict_items}},
            {"benchmark/getitem_dict_general.py",
             {benchmark_cpp::getitem_dict_run,
              benchmark_cpp::getitem_dict_items}},
            {"benchmark/getitem_str.py",
             {benchmark_cpp::getitem_str_run,
              benchmark_cpp::getitem_str_items}},
            {"benchmark/getitem_user.py",
             {benchmark_cpp::getitem_user_run,
              benchmark_cpp::getitem_user_items}},
            {"benchmark/getslice_list_nonstrided.py",
             {benchmark_cpp::getslice_list_nonstrided_run,
              benchmark_cpp::getslice_list_nonstrided_items}},
            {"benchmark/getslice_list_general.py",
             {benchmark_cpp::getslice_list_general_run,
              benchmark_cpp::getslice_list_general_items}},
            {"benchmark/getslice_tuple_nonstrided.py",
             {benchmark_cpp::getslice_tuple_nonstrided_run,
              benchmark_cpp::getslice_tuple_nonstrided_items}},
            {"benchmark/getslice_tuple_general.py",
             {benchmark_cpp::getslice_tuple_general_run,
              benchmark_cpp::getslice_tuple_general_items}},
            {"benchmark/getslice_str_nonstrided.py",
             {benchmark_cpp::getslice_str_nonstrided_run,
              benchmark_cpp::getslice_str_nonstrided_items}},
            {"benchmark/getslice_str_general.py",
             {benchmark_cpp::getslice_str_general_run,
              benchmark_cpp::getslice_str_general_items}},
            {"benchmark/setitem_list.py",
             {benchmark_cpp::setitem_list_run,
              benchmark_cpp::setitem_list_items}},
            {"benchmark/setitem_dict.py",
             {benchmark_cpp::setitem_dict_run,
              benchmark_cpp::setitem_dict_items}},
            {"benchmark/setitem_dict_general.py",
             {benchmark_cpp::setitem_dict_run,
              benchmark_cpp::setitem_dict_items}},
            {"benchmark/setitem_user.py",
             {benchmark_cpp::setitem_user_run,
              benchmark_cpp::setitem_user_items}},
            {"benchmark/for_loop_slow_path.py",
             {benchmark_cpp::for_loop_slow_path_run,
              benchmark_cpp::for_loop_slow_path_items}},
            {"benchmark/nested_for_loop.py",
             {benchmark_cpp::nested_for_loop_run,
              benchmark_cpp::nested_for_loop_items}},
            {"benchmark/exception_bare_handler_no_raise.py",
             {benchmark_cpp::exception_bare_handler_no_raise_run,
              benchmark_cpp::exception_bare_handler_no_raise_items}},
            {"benchmark/exception_typed_handler_no_raise.py",
             {benchmark_cpp::exception_typed_handler_no_raise_run,
              benchmark_cpp::exception_typed_handler_no_raise_items}},
            {"benchmark/exception_bare_handler_raise.py",
             {benchmark_cpp::exception_bare_handler_raise_run,
              benchmark_cpp::exception_bare_handler_raise_items}},
            {"benchmark/exception_typed_handler_raise.py",
             {benchmark_cpp::exception_typed_handler_raise_run,
              benchmark_cpp::exception_typed_handler_raise_items}},
            {"benchmark/class_instantiation.py",
             {benchmark_cpp::class_instantiation_run,
              benchmark_cpp::class_instantiation_items}},
            {"benchmark/class_instantiation_with_init.py",
             {benchmark_cpp::class_instantiation_with_init_run,
              benchmark_cpp::class_instantiation_with_init_items}},
            {"benchmark/instance_attribute_add_member.py",
             {benchmark_cpp::instance_attribute_add_member_run,
              benchmark_cpp::instance_attribute_add_member_items}},
            {"benchmark/instance_attribute_add_after_construction.py",
             {benchmark_cpp::instance_attribute_add_after_construction_run,
              benchmark_cpp::instance_attribute_add_after_construction_items}},
            {"benchmark/instance_attribute_read.py",
             {benchmark_cpp::instance_attribute_read_run,
              benchmark_cpp::instance_attribute_read_items}},
            {"benchmark/class_attribute_read.py",
             {benchmark_cpp::class_attribute_read_run,
              benchmark_cpp::class_attribute_read_items}},
            {"benchmark/instance_attribute_write.py",
             {benchmark_cpp::instance_attribute_write_run,
              benchmark_cpp::instance_attribute_write_items}},
            {"benchmark/class_attribute_write.py",
             {benchmark_cpp::class_attribute_write_run,
              benchmark_cpp::class_attribute_write_items}},
            {"benchmark/method_call.py",
             {benchmark_cpp::method_call_run,
              benchmark_cpp::method_call_items}},
            {"benchmark/method_keyword_call.py",
             {benchmark_cpp::method_keyword_call_run,
              benchmark_cpp::method_keyword_call_items}},
            {"benchmark/function_default_parameter.py",
             {benchmark_cpp::function_default_parameter_run,
              benchmark_cpp::function_default_parameter_items}},
            {"benchmark/expanded_call_tuple_direct.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_tuple.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_keywords_3_direct.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_keywords_3.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_keywords_10_direct.py",
             {benchmark_cpp::expanded_call_ten_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_keywords_10.py",
             {benchmark_cpp::expanded_call_ten_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_combined.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_mixed.py",
             {benchmark_cpp::expanded_call_mixed_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_collect_both.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_collect_all.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_collect_rest.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_method_function.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/expanded_call_method.py",
             {benchmark_cpp::expanded_call_three_run,
              benchmark_cpp::expanded_call_items}},
            {"benchmark/function_keyword.py",
             {benchmark_cpp::function_keyword_run,
              benchmark_cpp::function_keyword_items}},
            {"benchmark/function_keyword_mixed.py",
             {benchmark_cpp::function_keyword_mixed_run,
              benchmark_cpp::function_keyword_mixed_items}},
            {"benchmark/function_keyword_default.py",
             {benchmark_cpp::function_keyword_default_run,
              benchmark_cpp::function_keyword_default_items}},
            {"benchmark/function_kwargs_capture.py",
             {benchmark_cpp::function_kwargs_capture_run,
              benchmark_cpp::function_kwargs_capture_items}},
            {"benchmark/function_kwargs_lookup.py",
             {benchmark_cpp::function_kwargs_lookup_run,
              benchmark_cpp::function_kwargs_lookup_items}},
            {"benchmark/function_kwargs_mixed.py",
             {benchmark_cpp::function_kwargs_mixed_run,
              benchmark_cpp::function_kwargs_mixed_items}},
            {"benchmark/function_varargs.py",
             {benchmark_cpp::function_varargs_run,
              benchmark_cpp::function_varargs_items}},
            {"benchmark/function_varargs_with_positional.py",
             {benchmark_cpp::function_varargs_with_positional_run,
              benchmark_cpp::function_varargs_with_positional_items}},
            {"benchmark/global_read.py",
             {benchmark_cpp::global_read_run,
              benchmark_cpp::global_read_items}},
            {"benchmark/builtin_lookup.py",
             {benchmark_cpp::builtin_lookup_run,
              benchmark_cpp::builtin_lookup_items}},
            {"benchmark/global_write.py",
             {benchmark_cpp::global_write_run,
              benchmark_cpp::global_write_items}},
            {"benchmark/global_collectible_write.py",
             {benchmark_cpp::global_collectible_write_run,
              benchmark_cpp::global_collectible_write_items}},
            {"benchmark/global_add_delete.py",
             {benchmark_cpp::global_add_delete_run,
              benchmark_cpp::global_add_delete_items}},
            {"benchmark/function_default_varargs.py",
             {benchmark_cpp::function_default_varargs_run,
              benchmark_cpp::function_default_varargs_items}},
            {"benchmark/instance_attribute_collectible_write.py",
             {benchmark_cpp::instance_attribute_collectible_write_run,
              benchmark_cpp::instance_attribute_collectible_write_items}},
            {"benchmark/method_call_class_attribute_write.py",
             {benchmark_cpp::method_call_class_attribute_write_run,
              benchmark_cpp::method_call_class_attribute_write_items}},
            {"benchmark/memory_reclamation.py",
             {benchmark_cpp::memory_reclamation_run,
              benchmark_cpp::memory_reclamation_items}},
            {"benchmark/nbody.py",
             {benchmark_cpp::nbody_run, benchmark_cpp::nbody_items}},
            {"benchmark/pystone_lite.py",
             {benchmark_cpp::pystone_lite_run,
              benchmark_cpp::pystone_lite_items}},
            {"benchmark/pystone.py",
             {benchmark_cpp::pystone_run, benchmark_cpp::pystone_items}},
            {"benchmark/pystone_arithmetic.py",
             {benchmark_cpp::pystone_arithmetic_run,
              benchmark_cpp::pystone_arithmetic_items}},
        };

        auto it = cases.find(relative_path);
        if(it == cases.end())
        {
            throw std::runtime_error("no C++ benchmark equivalent registered");
        }
        return it->second;
    }

    std::string load_program_source(const char *relative_path)
    {
        std::ifstream input(std::string(CLOVERVM_SOURCE_DIR) + "/" +
                            relative_path);
        if(!input)
        {
            throw std::runtime_error("failed to open benchmark source file");
        }

        return std::string((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
    }

    class CppProgram
    {
    public:
        CppProgram(const char *relative_path, int64_t n)
            : fn_(get_benchmark_case(relative_path).run), n_(n)
        {
        }

        int64_t run() { return fn_(n_); }

    private:
        int64_t (*fn_)(int64_t);
        int64_t n_;
    };

    class CloverProgram
    {
    public:
        CloverProgram(const char *relative_path, int64_t n)
            : thread_(vm_.get_default_thread()), path_(relative_path),
              argument_(Value::from_smi(n)), entry_(thread_, load_entry())
        {
        }

        int64_t run() { return checked_result(call_entry()); }

        std::pair<int64_t, double> run_batch(int64_t batch_size)
        {
            Value result = Value::None();
            auto start = std::chrono::steady_clock::now();
            for(int64_t i = 0; i < batch_size; ++i)
            {
                result = call_entry();
                if(result.is_exception_marker())
                {
                    break;
                }
            }
            double elapsed = std::chrono::duration<double>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
            return {checked_result(result), elapsed};
        }

    private:
        TValue<Function> load_entry()
        {
            std::string source = load_program_source(path_);
            source += "\nrun\n";
            auto compilation = thread_->compile(
                std::wstring(source.begin(), source.end()).c_str(),
                StartRule::File);
            if(compilation.has_exception())
            {
                throw_pending_exception();
            }
            Value entry =
                thread_->run_clovervm_code_object(compilation.value());
            if(entry.is_exception_marker())
            {
                throw_pending_exception();
            }
            if(!TValueTraits<Function>::is_instance(entry))
            {
                throw std::runtime_error(
                    std::string(path_) +
                    " must define a Python function run(n)");
            }
            return TValue<Function>::from_value_assumed(entry);
        }

        [[nodiscard]] Value call_entry()
        {
            return thread_->call_clovervm_function(entry_.value(), argument_);
        }

        int64_t checked_result(Value result)
        {
            if(result.is_exception_marker())
            {
                throw_pending_exception();
            }
            if(!result.is_smi())
            {
                throw std::runtime_error(
                    std::string(path_) +
                    " produced a non-integer Clover result");
            }
            return result.get_smi();
        }

        [[noreturn]] void throw_pending_exception()
        {
            throw std::runtime_error(
                std::string(path_) + ": " +
                unicode::encode_utf8(format_pending_python_exception(thread_)));
        }

        VirtualMachine vm_;
        ThreadState *thread_;
        const char *path_;
        Value argument_;
        StackRoot<TValue<Function>> entry_;
    };

    class PythonSubprocess
    {
    public:
        PythonSubprocess(const char *relative_path, int64_t n)
        {
            int stdin_pipe[2];
            int stdout_pipe[2];
            if(pipe(stdin_pipe) != 0 || pipe(stdout_pipe) != 0)
            {
                throw std::runtime_error("failed to create pipes for python");
            }

            pid_ = fork();
            if(pid_ < 0)
            {
                throw std::runtime_error("failed to fork python subprocess");
            }
            if(pid_ == 0)
            {
                dup2(stdin_pipe[0], STDIN_FILENO);
                dup2(stdout_pipe[1], STDOUT_FILENO);
                close(stdin_pipe[0]);
                close(stdin_pipe[1]);
                close(stdout_pipe[0]);
                close(stdout_pipe[1]);

                std::string script_path = std::string(CLOVERVM_SOURCE_DIR) +
                                          "/benchmark/cpython_runner.py";
                std::string benchmark_path =
                    std::string(CLOVERVM_SOURCE_DIR) + "/" + relative_path;
                std::string n_arg = std::to_string(n);
                execlp("python3", "python3", script_path.c_str(),
                       benchmark_path.c_str(), n_arg.c_str(),
                       static_cast<char *>(nullptr));
                _exit(127);
            }

            close(stdin_pipe[0]);
            close(stdout_pipe[1]);
            stdin_ = fdopen(stdin_pipe[1], "w");
            stdout_ = fdopen(stdout_pipe[0], "r");
            if(stdin_ == nullptr || stdout_ == nullptr)
            {
                throw std::runtime_error("failed to open python stdio streams");
            }

            char buffer[256];
            if(fgets(buffer, sizeof(buffer), stdout_) == nullptr)
            {
                throw std::runtime_error("python subprocess failed to start");
            }
            if(std::string(buffer) != "READY\n")
            {
                throw std::runtime_error(
                    "python subprocess reported bad ready state");
            }
        }

        ~PythonSubprocess()
        {
            if(stdin_ != nullptr)
            {
                fputs("QUIT\n", stdin_);
                fflush(stdin_);
                fclose(stdin_);
            }
            if(stdout_ != nullptr)
            {
                fclose(stdout_);
            }
            if(pid_ > 0)
            {
                int status = 0;
                (void)waitpid(pid_, &status, 0);
            }
        }

        int64_t run() { return run_batch(1).first; }

        std::pair<int64_t, double> run_batch(int64_t batch_size)
        {
            std::string command = "RUN " + std::to_string(batch_size) + "\n";
            if(fputs(command.c_str(), stdin_) == EOF || fflush(stdin_) != 0)
            {
                throw std::runtime_error(
                    "failed to send run command to python");
            }

            char buffer[256];
            if(fgets(buffer, sizeof(buffer), stdout_) == nullptr)
            {
                throw std::runtime_error(
                    "failed to read python benchmark result");
            }

            std::istringstream input(buffer);
            int64_t result = 0;
            double elapsed_seconds = 0.0;
            if(!(input >> result >> elapsed_seconds))
            {
                throw std::runtime_error(
                    "failed to parse python benchmark result");
            }

            return {result, elapsed_seconds};
        }

    private:
        pid_t pid_ = -1;
        FILE *stdin_ = nullptr;
        FILE *stdout_ = nullptr;
    };

    std::string query_python_version()
    {
        int stdout_pipe[2];
        if(pipe(stdout_pipe) != 0)
        {
            throw std::runtime_error(
                "failed to create pipe for python version");
        }

        pid_t pid = fork();
        if(pid < 0)
        {
            throw std::runtime_error("failed to fork for python version");
        }
        if(pid == 0)
        {
            dup2(stdout_pipe[1], STDOUT_FILENO);
            close(stdout_pipe[0]);
            close(stdout_pipe[1]);
            execlp("python3", "python3", "-c",
                   "import platform, sys; "
                   "print(f\"{platform.python_implementation()} "
                   "{sys.version.split()[0]}\")",
                   static_cast<char *>(nullptr));
            _exit(127);
        }

        close(stdout_pipe[1]);
        FILE *output = fdopen(stdout_pipe[0], "r");
        if(output == nullptr)
        {
            throw std::runtime_error("failed to open python version stream");
        }

        char buffer[256];
        if(fgets(buffer, sizeof(buffer), output) == nullptr)
        {
            fclose(output);
            int status = 0;
            (void)waitpid(pid, &status, 0);
            throw std::runtime_error("failed to read python version");
        }

        fclose(output);
        int status = 0;
        (void)waitpid(pid, &status, 0);

        std::string version(buffer);
        if(!version.empty() && version.back() == '\n')
        {
            version.pop_back();
        }
        return version;
    }

    template <typename Program>
    std::unique_ptr<Program> make_program(const char *relative_path, int64_t n)
    {
        return std::make_unique<Program>(relative_path, n);
    }

    void verify_benchmark_result(const char *relative_path, int64_t n,
                                 int64_t expected, int64_t actual)
    {
        if(actual == expected)
        {
            return;
        }

        throw std::runtime_error(std::string("benchmark produced unexpected "
                                             "result for ") +
                                 relative_path + "/" + std::to_string(n) +
                                 ": expected " + std::to_string(expected) +
                                 ", got " + std::to_string(actual));
    }

    template <typename Program>
    double measure_batched_items_per_second(const char *relative_path,
                                            int64_t n, int64_t expected,
                                            int64_t items_per_iteration)
    {
        static std::unordered_map<std::string, double> cache;

        std::string key = std::string(relative_path) + "#" + std::to_string(n);
        auto it = cache.find(key);
        if(it != cache.end())
        {
            return it->second;
        }

        Program program(relative_path, n);
        verify_benchmark_result(relative_path, n, expected, program.run());

        const int64_t batch_size =
            std::max<int64_t>(1, 1000000 / items_per_iteration);
        int64_t total_items = 0;
        double total_seconds = 0.0;
        while(total_seconds < 0.1)
        {
            auto [result, elapsed_seconds] = program.run_batch(batch_size);
            verify_benchmark_result(relative_path, n, expected, result);
            total_items += batch_size * items_per_iteration;
            total_seconds += elapsed_seconds;
        }

        double throughput = total_items / total_seconds;
        cache.emplace(key, throughput);
        return throughput;
    }

    template <typename Program>
    double measure_items_per_second(const char *relative_path, int64_t n,
                                    int64_t expected,
                                    int64_t items_per_iteration)
    {
        static std::unordered_map<std::string, double> cache;

        std::string key = std::string(relative_path) + "#" + std::to_string(n);
        auto it = cache.find(key);
        if(it != cache.end())
        {
            return it->second;
        }

        Program program(relative_path, n);
        verify_benchmark_result(relative_path, n, expected, program.run());

        int64_t total_items = 0;
        auto start = std::chrono::steady_clock::now();
        auto now = start;
        while(std::chrono::duration<double>(now - start).count() < 0.1)
        {
            verify_benchmark_result(relative_path, n, expected, program.run());
            total_items += items_per_iteration;
            now = std::chrono::steady_clock::now();
        }

        double total_seconds =
            std::chrono::duration<double>(now - start).count();
        double throughput = total_items / total_seconds;
        cache.emplace(key, throughput);
        return throughput;
    }

    double round_to_n_significant_digits(double value, uint32_t n)
    {
        if(value == 0.0)
        {
            return value;
        }
        double scale =
            std::pow(10.0, static_cast<double>(n - 1) -
                               std::floor(std::log10(std::abs(value))));
        return std::round(value * scale) / scale;
    }

    void set_comparison_counters(benchmark::State &state,
                                 const char *relative_path, int64_t n,
                                 int64_t expected, int64_t items_per_iteration)
    {
        double clover_items_per_second =
            measure_items_per_second<CloverProgram>(relative_path, n, expected,
                                                    items_per_iteration);
        state.counters["vs_cpython"] = round_to_n_significant_digits(
            clover_items_per_second /
                measure_batched_items_per_second<PythonSubprocess>(
                    relative_path, n, expected, items_per_iteration),
            3);
        state.counters["vs_cpp"] = round_to_n_significant_digits(
            clover_items_per_second /
                measure_items_per_second<CppProgram>(relative_path, n, expected,
                                                     items_per_iteration),
            3);
    }

    void run_python_comparison_case(benchmark::State &state, const char *path,
                                    int64_t n, int64_t expected)
    {
        try
        {
            CloverProgram program(path, n);
            verify_benchmark_result(path, n, expected, program.run());
            for(auto _: state)
            {
                benchmark::DoNotOptimize(program.run());
            }
            state.SetItemsProcessed(state.iterations() * n);
            state.counters["vs_cpython"] = round_to_n_significant_digits(
                measure_batched_items_per_second<CloverProgram>(path, n,
                                                                expected, n) /
                    measure_batched_items_per_second<PythonSubprocess>(
                        path, n, expected, n),
                3);
        }
        catch(const std::exception &err)
        {
            state.SkipWithError(err.what());
        }
    }

    // Each call completes one workload. Keep batches bounded independently of
    // the workload's input size and time both VMs through their batch runners.
    template <typename Program>
    double measure_workload(const char *path, int64_t n, int64_t expected)
    {
        Program program(path, n);
        verify_benchmark_result(path, n, expected, program.run());
        double seconds = 0.0;
        int64_t runs = 0;
        do
        {
            auto [result, elapsed] = program.run_batch(1);
            verify_benchmark_result(path, n, expected, result);
            seconds += elapsed;
            ++runs;
        }
        while(seconds < 0.25);
        return 1e3 * seconds / runs;
    }

    void run_workload_comparison_case(benchmark::State &state, const char *path,
                                      int64_t n, int64_t expected,
                                      int64_t (*cpp_run)(int64_t) = nullptr)
    {
        try
        {
            CloverProgram program(path, n);
            verify_benchmark_result(path, n, expected, program.run());
            for(auto _: state)
            {
                benchmark::DoNotOptimize(program.run());
            }
            state.SetItemsProcessed(state.iterations());
            const double clover_ms =
                measure_workload<CloverProgram>(path, n, expected);
            const double cpython_ms =
                measure_workload<PythonSubprocess>(path, n, expected);
            state.counters["clover_ms"] = clover_ms;
            state.counters["cpython_ms"] = cpython_ms;
            state.counters["vs_cpython"] =
                round_to_n_significant_digits(cpython_ms / clover_ms, 3);
            if(cpp_run != nullptr)
            {
                verify_benchmark_result(path, n, expected, cpp_run(n));
                const auto start = std::chrono::steady_clock::now();
                double seconds = 0.0;
                int64_t runs = 0;
                do
                {
                    benchmark::DoNotOptimize(cpp_run(n));
                    ++runs;
                    seconds = std::chrono::duration<double>(
                                  std::chrono::steady_clock::now() - start)
                                  .count();
                }
                while(seconds < 0.25);
                const double cpp_ms = 1e3 * seconds / runs;
                state.counters["cpp_ms"] = cpp_ms;
                state.counters["vs_cpp"] =
                    round_to_n_significant_digits(cpp_ms / clover_ms, 3);
            }
        }
        catch(const std::exception &err)
        {
            state.SkipWithError(err.what());
        }
    }

    template <typename Program>
    void run_benchmark_case(benchmark::State &state, const char *relative_path,
                            int64_t n)
    {
        try
        {
            BenchmarkCase benchmark_case = get_benchmark_case(relative_path);
            int64_t expected = benchmark_case.run(n);
            int64_t items_per_iteration = benchmark_case.items(n);

            std::unique_ptr<Program> program;
            program = make_program<Program>(relative_path, n);

            verify_benchmark_result(relative_path, n, expected, program->run());

            for(auto _: state)
            {
                benchmark::DoNotOptimize(program->run());
            }

            state.SetItemsProcessed(state.iterations() * items_per_iteration);

            if constexpr(std::is_same_v<Program, CloverProgram>)
            {
                set_comparison_counters(state, relative_path, n, expected,
                                        items_per_iteration);
            }
        }
        catch(const std::exception &err)
        {
            state.SkipWithError(err.what());
        }
    }
}  // namespace

template <typename Program>
static void BM_RecursiveFibonacci(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/recursive_fib.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_RecursiveFibonacci, CloverProgram)
    ->Name("BM_RecursiveFibonacci")
    ->Arg(25);

template <typename Program>
static void BM_IterativeFibonacci(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/iterative_fib.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_IterativeFibonacci, CloverProgram)
    ->Name("BM_IterativeFibonacci")
    ->Arg(100000);

template <typename Program> static void BM_Mandelbrot(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/mandelbrot.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_Mandelbrot, CloverProgram)
    ->Name("BM_Mandelbrot")
    ->Arg(100);

template <typename Program> static void BM_WhileLoop(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/while_loop.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_WhileLoop, CloverProgram)
    ->Name("BM_WhileLoop")
    ->Arg(100000);

template <typename Program> static void BM_ForLoop(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/for_loop.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ForLoop, CloverProgram)->Name("BM_ForLoop")->Arg(100000);

template <typename Program> static void BM_GetItemList(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getitem_list.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetItemList, CloverProgram)
    ->Name("BM_GetItemList")
    ->Arg(100000);

template <typename Program> static void BM_GetItemTuple(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getitem_tuple.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetItemTuple, CloverProgram)
    ->Name("BM_GetItemTuple")
    ->Arg(100000);

template <typename Program>
static void BM_GetItemDictStringKeyed(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getitem_dict.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetItemDictStringKeyed, CloverProgram)
    ->Name("BM_GetItemDictStringKeyed")
    ->Arg(100000);

template <typename Program>
static void BM_GetItemDictGeneral(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getitem_dict_general.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetItemDictGeneral, CloverProgram)
    ->Name("BM_GetItemDictGeneral")
    ->Arg(100000);

template <typename Program> static void BM_GetItemStr(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getitem_str.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetItemStr, CloverProgram)
    ->Name("BM_GetItemStr")
    ->Arg(100000);

template <typename Program> static void BM_GetItemUser(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getitem_user.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetItemUser, CloverProgram)
    ->Name("BM_GetItemUser")
    ->Arg(100000);

template <typename Program>
static void BM_GetSliceListNonstrided(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getslice_list_nonstrided.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetSliceListNonstrided, CloverProgram)
    ->Name("BM_GetSliceListNonstrided")
    ->Arg(100000);

template <typename Program>
static void BM_GetSliceListGeneral(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getslice_list_general.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetSliceListGeneral, CloverProgram)
    ->Name("BM_GetSliceListGeneral")
    ->Arg(100000);

template <typename Program>
static void BM_GetSliceTupleNonstrided(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getslice_tuple_nonstrided.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetSliceTupleNonstrided, CloverProgram)
    ->Name("BM_GetSliceTupleNonstrided")
    ->Arg(100000);

template <typename Program>
static void BM_GetSliceTupleGeneral(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getslice_tuple_general.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetSliceTupleGeneral, CloverProgram)
    ->Name("BM_GetSliceTupleGeneral")
    ->Arg(100000);

template <typename Program>
static void BM_GetSliceStrNonstrided(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getslice_str_nonstrided.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetSliceStrNonstrided, CloverProgram)
    ->Name("BM_GetSliceStrNonstrided")
    ->Arg(100000);

template <typename Program>
static void BM_GetSliceStrGeneral(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/getslice_str_general.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GetSliceStrGeneral, CloverProgram)
    ->Name("BM_GetSliceStrGeneral")
    ->Arg(100000);

template <typename Program> static void BM_SetItemList(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/setitem_list.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_SetItemList, CloverProgram)
    ->Name("BM_SetItemList")
    ->Arg(100000);

template <typename Program>
static void BM_SetItemDictStringKeyed(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/setitem_dict.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_SetItemDictStringKeyed, CloverProgram)
    ->Name("BM_SetItemDictStringKeyed")
    ->Arg(100000);

template <typename Program>
static void BM_SetItemDictGeneral(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/setitem_dict_general.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_SetItemDictGeneral, CloverProgram)
    ->Name("BM_SetItemDictGeneral")
    ->Arg(100000);

template <typename Program> static void BM_SetItemUser(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/setitem_user.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_SetItemUser, CloverProgram)
    ->Name("BM_SetItemUser")
    ->Arg(100000);

template <typename Program>
static void BM_ForLoopSlowPath(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/for_loop_slow_path.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ForLoopSlowPath, CloverProgram)
    ->Name("BM_ForLoopSlowPath")
    ->Arg(100000);

template <typename Program>
static void BM_NestedForLoop(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/nested_for_loop.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_NestedForLoop, CloverProgram)
    ->Name("BM_NestedForLoop")
    ->Arg(100000);

template <typename Program>
static void BM_ExceptionBareHandlerNoRaise(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/exception_bare_handler_no_raise.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExceptionBareHandlerNoRaise, CloverProgram)
    ->Name("BM_ExceptionBareHandlerNoRaise")
    ->Arg(100000);

template <typename Program>
static void BM_ExceptionTypedHandlerNoRaise(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/exception_typed_handler_no_raise.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExceptionTypedHandlerNoRaise, CloverProgram)
    ->Name("BM_ExceptionTypedHandlerNoRaise")
    ->Arg(100000);

template <typename Program>
static void BM_ExceptionBareHandlerRaise(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/exception_bare_handler_raise.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExceptionBareHandlerRaise, CloverProgram)
    ->Name("BM_ExceptionBareHandlerRaise")
    ->Arg(10000);

template <typename Program>
static void BM_ExceptionTypedHandlerRaise(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/exception_typed_handler_raise.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExceptionTypedHandlerRaise, CloverProgram)
    ->Name("BM_ExceptionTypedHandlerRaise")
    ->Arg(10000);

template <typename Program>
static void BM_ClassInstantiationNoInit(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/class_instantiation.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ClassInstantiationNoInit, CloverProgram)
    ->Name("BM_ClassInstantiationNoInit")
    ->Arg(100000);

template <typename Program>
static void BM_ClassInstantiationWithInit(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/class_instantiation_with_init.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ClassInstantiationWithInit, CloverProgram)
    ->Name("BM_ClassInstantiationWithInit")
    ->Arg(100000);

template <typename Program>
static void BM_StrConstructorString(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/str_constructor_string.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_StrConstructorString, CloverProgram)
    ->Name("BM_StrConstructorString")
    ->Arg(100000);

template <typename Program>
static void BM_StrConstructorInt(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/str_constructor_int.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_StrConstructorInt, CloverProgram)
    ->Name("BM_StrConstructorInt")
    ->Arg(100000);

template <typename Program>
static void BM_FloatConstructorFloat(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/float_constructor_float.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FloatConstructorFloat, CloverProgram)
    ->Name("BM_FloatConstructorFloat")
    ->Arg(100000);

template <typename Program>
static void BM_FloatConstructorInt(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/float_constructor_int.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FloatConstructorInt, CloverProgram)
    ->Name("BM_FloatConstructorInt")
    ->Arg(100000);

template <typename Program>
static void BM_FloatConstructorString(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/float_constructor_string.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FloatConstructorString, CloverProgram)
    ->Name("BM_FloatConstructorString")
    ->Arg(100000);

template <typename Program>
static void BM_IntConstructorInt(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/int_constructor_int.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_IntConstructorInt, CloverProgram)
    ->Name("BM_IntConstructorInt")
    ->Arg(100000);

template <typename Program>
static void BM_IntConstructorString(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/int_constructor_string.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_IntConstructorString, CloverProgram)
    ->Name("BM_IntConstructorString")
    ->Arg(100000);

template <typename Program>
static void BM_InstanceAttributeAddMember(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/instance_attribute_add_member.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_InstanceAttributeAddMember, CloverProgram)
    ->Name("BM_InstanceAttributeAddMember")
    ->Arg(100000);

template <typename Program>
static void BM_InstanceAttributeAddAfterConstruction(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/instance_attribute_add_after_construction.py",
        state.range(0));
}
BENCHMARK_TEMPLATE(BM_InstanceAttributeAddAfterConstruction, CloverProgram)
    ->Name("BM_InstanceAttributeAddAfterConstruction")
    ->Arg(100000);

template <typename Program>
static void BM_InstanceAttributeRead(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/instance_attribute_read.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_InstanceAttributeRead, CloverProgram)
    ->Name("BM_InstanceAttributeRead")
    ->Arg(100000);

template <typename Program>
static void BM_ClassAttributeRead(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/class_attribute_read.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ClassAttributeRead, CloverProgram)
    ->Name("BM_ClassAttributeRead")
    ->Arg(100000);

template <typename Program>
static void BM_InstanceAttributeWrite(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/instance_attribute_write.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_InstanceAttributeWrite, CloverProgram)
    ->Name("BM_InstanceAttributeWrite")
    ->Arg(100000);

static void BM_MatchedAttribute(benchmark::State &state, const char *path)
{
    const int64_t n = state.range(0);
    run_python_comparison_case(state, path, n, n);
}
BENCHMARK_CAPTURE(BM_MatchedAttribute, ReadSlot,
                  "benchmark/matched_attribute/read_slot.py")
    ->Name("BM_MatchedAttributeRead/Slot")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, ReadProperty,
                  "benchmark/matched_attribute/read_property.py")
    ->Name("BM_MatchedAttributeRead/Property")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, ReadDescriptor,
                  "benchmark/matched_attribute/read_descriptor.py")
    ->Name("BM_MatchedAttributeRead/PythonDescriptor")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, WriteSlot,
                  "benchmark/matched_attribute/write_slot.py")
    ->Name("BM_MatchedAttributeWrite/Slot")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, WriteProperty,
                  "benchmark/matched_attribute/write_property.py")
    ->Name("BM_MatchedAttributeWrite/Property")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, WriteDescriptor,
                  "benchmark/matched_attribute/write_descriptor.py")
    ->Name("BM_MatchedAttributeWrite/PythonDescriptor")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, DeleteSlot,
                  "benchmark/matched_attribute/reset_and_delete_slot.py")
    ->Name("BM_MatchedAttributeResetAndDelete/Slot")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, DeleteProperty,
                  "benchmark/matched_attribute/reset_and_delete_property.py")
    ->Name("BM_MatchedAttributeResetAndDelete/Property")
    ->Arg(100000);
BENCHMARK_CAPTURE(BM_MatchedAttribute, DeleteDescriptor,
                  "benchmark/matched_attribute/reset_and_delete_descriptor.py")
    ->Name("BM_MatchedAttributeResetAndDelete/PythonDescriptor")
    ->Arg(100000);

template <typename Program>
static void BM_ClassAttributeWrite(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/class_attribute_write.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ClassAttributeWrite, CloverProgram)
    ->Name("BM_ClassAttributeWrite")
    ->Arg(100000);

template <typename Program> static void BM_MethodCall(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/method_call.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_MethodCall, CloverProgram)
    ->Name("BM_MethodCall")
    ->Arg(100000);

template <typename Program>
static void BM_MethodKeywordCall(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/method_keyword_call.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_MethodKeywordCall, CloverProgram)
    ->Name("BM_MethodKeywordCall")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionDefaultParameter(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/function_default_parameter.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionDefaultParameter, CloverProgram)
    ->Name("BM_FunctionDefaultParameter")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallTupleDirect(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/expanded_call_tuple_direct.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallTupleDirect, CloverProgram)
    ->Name("BM_ExpandedCallTupleDirect")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallTuple(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/expanded_call_tuple.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallTuple, CloverProgram)
    ->Name("BM_ExpandedCallTuple")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallKeywords3Direct(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/expanded_call_keywords_3_direct.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallKeywords3Direct, CloverProgram)
    ->Name("BM_ExpandedCallKeywords3Direct")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallKeywords3(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/expanded_call_keywords_3.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallKeywords3, CloverProgram)
    ->Name("BM_ExpandedCallKeywords3")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallKeywords10Direct(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/expanded_call_keywords_10_direct.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallKeywords10Direct, CloverProgram)
    ->Name("BM_ExpandedCallKeywords10Direct")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallKeywords10(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/expanded_call_keywords_10.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallKeywords10, CloverProgram)
    ->Name("BM_ExpandedCallKeywords10")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallCombined(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/expanded_call_combined.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallCombined, CloverProgram)
    ->Name("BM_ExpandedCallCombined")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallMixed(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/expanded_call_mixed.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallMixed, CloverProgram)
    ->Name("BM_ExpandedCallMixed")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallCollectBoth(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/expanded_call_collect_both.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallCollectBoth, CloverProgram)
    ->Name("BM_ExpandedCallCollectBoth")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallCollectAll(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/expanded_call_collect_all.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallCollectAll, CloverProgram)
    ->Name("BM_ExpandedCallCollectAll")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallCollectRest(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/expanded_call_collect_rest.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallCollectRest, CloverProgram)
    ->Name("BM_ExpandedCallCollectRest")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallMethodFunction(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/expanded_call_method_function.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallMethodFunction, CloverProgram)
    ->Name("BM_ExpandedCallMethodFunction")
    ->Arg(100000);

template <typename Program>
static void BM_ExpandedCallMethod(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/expanded_call_method.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_ExpandedCallMethod, CloverProgram)
    ->Name("BM_ExpandedCallMethod")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionKeyword(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_keyword.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionKeyword, CloverProgram)
    ->Name("BM_FunctionKeyword")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionKeywordMixed(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_keyword_mixed.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionKeywordMixed, CloverProgram)
    ->Name("BM_FunctionKeywordMixed")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionKeywordDefault(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_keyword_default.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionKeywordDefault, CloverProgram)
    ->Name("BM_FunctionKeywordDefault")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionKwargsCapture(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_kwargs_capture.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionKwargsCapture, CloverProgram)
    ->Name("BM_FunctionKwargsCapture")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionKwargsLookup(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_kwargs_lookup.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionKwargsLookup, CloverProgram)
    ->Name("BM_FunctionKwargsLookup")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionKwargsMixed(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_kwargs_mixed.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionKwargsMixed, CloverProgram)
    ->Name("BM_FunctionKwargsMixed")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionVarargs(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_varargs.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionVarargs, CloverProgram)
    ->Name("BM_FunctionVarargs")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionVarargsWithPositional(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/function_varargs_with_positional.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionVarargsWithPositional, CloverProgram)
    ->Name("BM_FunctionVarargsWithPositional")
    ->Arg(100000);

template <typename Program> static void BM_GlobalRead(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/global_read.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GlobalRead, CloverProgram)
    ->Name("BM_GlobalRead")
    ->Arg(100000);

template <typename Program>
static void BM_BuiltinLookup(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/builtin_lookup.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_BuiltinLookup, CloverProgram)
    ->Name("BM_BuiltinLookup")
    ->Arg(100000);

template <typename Program> static void BM_GlobalWrite(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/global_write.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GlobalWrite, CloverProgram)
    ->Name("BM_GlobalWrite")
    ->Arg(100000);

template <typename Program>
static void BM_GlobalCollectibleWrite(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/global_collectible_write.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GlobalCollectibleWrite, CloverProgram)
    ->Name("BM_GlobalCollectibleWrite")
    ->Arg(100000);

template <typename Program>
static void BM_GlobalAddDelete(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/global_add_delete.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_GlobalAddDelete, CloverProgram)
    ->Name("BM_GlobalAddDelete")
    ->Arg(100000);

template <typename Program>
static void BM_FunctionDefaultVarargs(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/function_default_varargs.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_FunctionDefaultVarargs, CloverProgram)
    ->Name("BM_FunctionDefaultVarargs")
    ->Arg(100000);

template <typename Program>
static void BM_InstanceAttributeCollectibleWrite(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/instance_attribute_collectible_write.py",
        state.range(0));
}
BENCHMARK_TEMPLATE(BM_InstanceAttributeCollectibleWrite, CloverProgram)
    ->Name("BM_InstanceAttributeCollectibleWrite")
    ->Arg(100000);

template <typename Program>
static void BM_MethodCallClassAttributeWrite(benchmark::State &state)
{
    run_benchmark_case<Program>(
        state, "benchmark/method_call_class_attribute_write.py",
        state.range(0));
}
BENCHMARK_TEMPLATE(BM_MethodCallClassAttributeWrite, CloverProgram)
    ->Name("BM_MethodCallClassAttributeWrite")
    ->Arg(100000);

template <typename Program>
static void BM_MemoryReclamation(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/memory_reclamation.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_MemoryReclamation, CloverProgram)
    ->Name("BM_MemoryReclamation")
    ->Arg(100000);

template <typename Program> static void BM_NBody(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/nbody.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_NBody, CloverProgram)->Name("BM_NBody")->Arg(100000);

template <typename Program> static void BM_PystoneLite(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/pystone_lite.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_PystoneLite, CloverProgram)
    ->Name("BM_PystoneLite")
    ->Arg(10000);

template <typename Program> static void BM_Pystone(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/pystone.py", state.range(0));
}
BENCHMARK_TEMPLATE(BM_Pystone, CloverProgram)->Name("BM_Pystone")->Arg(10000);

template <typename Program>
static void BM_PystoneArithmetic(benchmark::State &state)
{
    run_benchmark_case<Program>(state, "benchmark/pystone_arithmetic.py",
                                state.range(0));
}
BENCHMARK_TEMPLATE(BM_PystoneArithmetic, CloverProgram)
    ->Name("BM_PystoneArithmetic")
    ->Arg(10000);

// End-to-end builtin formatting, including result allocation and dispatch.
static void BM_IntBaseFormatting(benchmark::State &state)
{
    const char *paths[] = {
        "benchmark/int_base_bin_smi.py",    "benchmark/int_base_oct_smi.py",
        "benchmark/int_base_hex_smi.py",    "benchmark/int_base_bin_bigint.py",
        "benchmark/int_base_oct_bigint.py", "benchmark/int_base_hex_bigint.py"};
    const int64_t lengths[] = {62, 23, 18, 1027, 344, 259};
    const int64_t n = 10000;
    const size_t index = static_cast<size_t>(state.range(0));
    run_python_comparison_case(state, paths[index], n, n * lengths[index]);
}
BENCHMARK(BM_IntBaseFormatting)->DenseRange(0, 5);

// Isolate the invocation cost of selectively clearing locals, without heap
// allocation in the callee for modes 0-4 and 6. Modes: definite writes,
// one/eight mixed locals, one/eight loop locals, for target, definite loop
// local.
static void BM_LocalEntryClears(benchmark::State &state)
{
    constexpr const char *path = "benchmark/local_entry_clears.py";
    constexpr int64_t n = 10000;
    try
    {
        CloverProgram program(path, state.range(0));
        verify_benchmark_result(path, state.range(0), n * (n - 1) / 2,
                                program.run());
        for(auto _: state)
        {
            benchmark::DoNotOptimize(program.run());
        }
        state.SetItemsProcessed(state.iterations() * n);
    }
    catch(const std::exception &err)
    {
        state.SkipWithError(err.what());
    }
}
BENCHMARK(BM_LocalEntryClears)->DenseRange(0, 6);

void register_store_first_insertion_benchmarks();

int main(int argc, char **argv)
{
    // The paired probe needs a minor collection before each timed batch.
    const char *first_insertion =
        std::getenv("CLOVERVM_BENCHMARK_FIRST_INSERTION");
    if(first_insertion != nullptr && std::string_view(first_insertion) == "1")
        register_store_first_insertion_benchmarks();

    try
    {
        benchmark::AddCustomContext("CPython", query_python_version());
    }
    catch(const std::exception &err)
    {
        benchmark::AddCustomContext("CPython", std::string("unavailable (") +
                                                   err.what() + ")");
    }

    benchmark::Initialize(&argc, argv);
    if(benchmark::ReportUnrecognizedArguments(argc, argv))
    {
        return 1;
    }
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}

static void BM_Richards(benchmark::State &state)
{
    run_workload_comparison_case(state, "benchmark/workloads/richards.py", 1000,
                                 0, benchmark_cpp::richards_run);
}
BENCHMARK(BM_Richards);

static void BM_GCManyObjects(benchmark::State &state)
{
    run_workload_comparison_case(state, "benchmark/workloads/gc_many_objs.py",
                                 100, 1);
}
BENCHMARK(BM_GCManyObjects);

static void BM_ShortLivedObjectAllocation(benchmark::State &state)
{
    run_python_comparison_case(
        state, "benchmark/workloads/short_lived_object_allocation.py",
        1'000'000, 0);
}
BENCHMARK(BM_ShortLivedObjectAllocation);

static void BM_Hexiom(benchmark::State &state)
{
    run_workload_comparison_case(state, "benchmark/workloads/hexiom.py", 1, 0);
}
BENCHMARK(BM_Hexiom);

static void BM_Havlak(benchmark::State &state)
{
    run_workload_comparison_case(state, "benchmark/workloads/havlak.py", 1500,
                                 0);
}
BENCHMARK(BM_Havlak);

static void BM_Raytrace(benchmark::State &state)
{
    try
    {
        benchmark_cpp::validate_raytrace();
        run_workload_comparison_case(state, "benchmark/workloads/raytrace.py",
                                     100, 0, benchmark_cpp::raytrace_run);
    }
    catch(const std::exception &err)
    {
        state.SkipWithError(err.what());
    }
}
BENCHMARK(BM_Raytrace);

static void BM_NQueens(benchmark::State &state)
{
    run_workload_comparison_case(state, "benchmark/workloads/nqueens.py", 10,
                                 724);
}
BENCHMARK(BM_NQueens);

static void BM_Fannkuch(benchmark::State &state)
{
    run_workload_comparison_case(state, "benchmark/workloads/fannkuch.py", 9,
                                 30, benchmark_cpp::fannkuch_run);
}
BENCHMARK(BM_Fannkuch);

static void BM_FannkuchRedux(benchmark::State &state)
{
    constexpr const char *path = "benchmark/workloads/fannkuch_redux.py";
    try
    {
        verify_benchmark_result(path, 7, 228 * 128 + 16,
                                benchmark_cpp::fannkuch_redux_run(7));
        run_workload_comparison_case(state, path, 9, 8629 * 128 + 30,
                                     benchmark_cpp::fannkuch_redux_run);
    }
    catch(const std::exception &err)
    {
        state.SkipWithError(err.what());
    }
}
BENCHMARK(BM_FannkuchRedux);

static void BM_SpectralNorm(benchmark::State &state)
{
    try
    {
        benchmark_cpp::validate_spectral_norm();
        run_workload_comparison_case(
            state, "benchmark/workloads/spectral_norm.py", 130, 1'265'977'329,
            benchmark_cpp::spectral_norm_run);
    }
    catch(const std::exception &err)
    {
        state.SkipWithError(err.what());
    }
}
BENCHMARK(BM_SpectralNorm);
