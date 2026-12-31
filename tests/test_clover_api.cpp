#include <clovervm/clovervm.h>

#include "build_config.h"
#include <barrier>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fcntl.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <signal.h>
#include <string>
#include <thread>
#include <type_traits>
#include <unistd.h>

namespace
{
    void host_sigpipe_handler(int) {}

    bool has_sigpipe_handler(void (*handler)(int))
    {
        struct sigaction action;
        return sigaction(SIGPIPE, nullptr, &action) == 0 &&
               action.sa_handler == handler;
    }

    void check_preservation(void (*handler)(int))
    {
        if(signal(SIGPIPE, handler) == SIG_ERR)
            _exit(1);
        clover_vm_config config;
        clover_vm_config_init(&config);
        clover_vm *vm = clover_vm_new(&config);
        if(vm == nullptr || !has_sigpipe_handler(handler))
            _exit(2);
        // Caller configuration is not retained by the VM.
        config.signal_policy = CLOVER_SIGNALS_INSTALL;
        if(clover_vm_run_string(vm, "assert 1 + 2 == 3", 0, nullptr) !=
           CLOVER_STATUS_OK)
            _exit(3);
        clover_vm_destroy(vm);
        if(!has_sigpipe_handler(handler))
            _exit(4);
        _exit(0);
    }
}  // namespace

TEST(CloverApi, ConfigurationDefaultsLeaveSignalsUnchanged)
{
    clover_vm_config config;
    clover_vm_config_init(&config);
    EXPECT_EQ(CLOVER_SIGNALS_LEAVE_UNCHANGED, config.signal_policy);
    EXPECT_EQ(0u, config.argc);
    EXPECT_EQ(nullptr, config.argv);
    EXPECT_EQ(CLOVER_SYSTEM_EXIT_SILENT, config.system_exit_output);
    config.signal_policy = CLOVER_SIGNALS_INSTALL;
    config.system_exit_output = CLOVER_SYSTEM_EXIT_REPORT;
    const char *arguments[] = {"script.py"};
    config.argc = 1;
    config.argv = arguments;
    clover_vm_config_init(&config);
    EXPECT_EQ(CLOVER_SIGNALS_LEAVE_UNCHANGED, config.signal_policy);
    EXPECT_EQ(0u, config.argc);
    EXPECT_EQ(nullptr, config.argv);
    EXPECT_EQ(CLOVER_SYSTEM_EXIT_SILENT, config.system_exit_output);
}

TEST(CloverApi, ConfigurationCopiesArgvIntoTheNewVm)
{
    clover_vm_config config;
    clover_vm_config_init(&config);
    char script[] = "script.py";
    const char *arguments[] = {script, "", "caf\xc3\xa9"};
    config.argc = 3;
    config.argv = arguments;
    clover_vm *vm = clover_vm_new(&config);
    ASSERT_NE(nullptr, vm);
    script[0] = 'X';
    arguments[2] = nullptr;
    clover_vm_config_init(&config);
    EXPECT_EQ(CLOVER_STATUS_OK,
              clover_vm_run_string(
                  vm,
                  "import sys\n"
                  "assert sys.argv == ['script.py', '', 'caf\\u00e9']\n"
                  "assert sys.orig_argv == ['']\n",
                  0, nullptr));
    clover_vm_destroy(vm);
}

TEST(CloverApi, IndependentVmsCanRunAndCollectConcurrently)
{
    using Vm = std::unique_ptr<clover_vm, decltype(&clover_vm_destroy)>;
    auto make_vm = [](const char *name) {
        clover_vm_config config;
        clover_vm_config_init(&config);
        config.argc = 1;
        config.argv = &name;
        Vm vm(clover_vm_new(&config), clover_vm_destroy);
        if(vm)
        {
            EXPECT_EQ(CLOVER_STATUS_OK,
                      clover_vm_run_string(vm.get(),
                                           "import sys, _math\n"
                                           "_math.marker = [sys.argv[0]]\n",
                                           0, nullptr));
        }
        return vm;
    };

    auto check_vm = [](clover_vm *vm, const char *name) {
        ASSERT_NE(nullptr, vm);
        std::string source = "import sys, gc, _math\n"
                             "expected = '" +
                             std::string(name) +
                             "'\n"
                             "assert sys.argv == [expected]\n"
                             "gc.collect(0)\n"
                             "gc.collect()\n"
                             "assert _math.marker == [expected]\n"
                             "assert _math.sqrt(4.0) == 2.0\n";
        EXPECT_EQ(CLOVER_STATUS_OK,
                  clover_vm_run_string(vm, source.c_str(), 0, nullptr));
    };

    // Both module instances must have been written before either is checked.
    // Keep each VM on its owning thread, including during destruction.
    std::barrier ready(2);
    std::thread worker([&] {
        Vm second = make_vm("second");
        ready.arrive_and_wait();
        check_vm(second.get(), "second");
    });
    Vm first = make_vm("first");
    ready.arrive_and_wait();
    check_vm(first.get(), "first");
    worker.join();
    check_vm(first.get(), "first");
}

TEST(CloverApi, DefaultConfigurationPreservesDefaultSignalDisposition)
{
    ASSERT_EXIT(check_preservation(SIG_DFL), ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, DefaultConfigurationPreservesCustomHostHandler)
{
    ASSERT_EXIT(check_preservation(host_sigpipe_handler),
                ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, DefaultConfigurationPreservesIgnoredSignal)
{
    ASSERT_EXIT(check_preservation(SIG_IGN), ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, InstallationIsProcessWideAndNotRestoredByDestruction)
{
    ASSERT_EXIT(
        {
            if(signal(SIGPIPE, host_sigpipe_handler) == SIG_ERR)
                _exit(1);
            clover_vm *installed;
            {
                clover_vm_config config;
                clover_vm_config_init(&config);
                config.signal_policy = CLOVER_SIGNALS_INSTALL;
                installed = clover_vm_new(&config);
            }
            if(installed == nullptr || !has_sigpipe_handler(SIG_IGN))
                _exit(2);
            clover_vm_config leave;
            clover_vm_config_init(&leave);
            clover_vm *unchanged = clover_vm_new(&leave);
            if(unchanged == nullptr || !has_sigpipe_handler(SIG_IGN))
                _exit(3);
            clover_vm_destroy(installed);
            if(!has_sigpipe_handler(SIG_IGN))
                _exit(4);
            if(clover_vm_run_string(unchanged, "assert 1 + 2 == 3", 0,
                                    nullptr) != CLOVER_STATUS_OK)
                _exit(5);
            clover_vm_destroy(unchanged);
            if(!has_sigpipe_handler(SIG_IGN))
                _exit(6);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, InvalidConfigurationDoesNotChangeSignalDisposition)
{
    ASSERT_EXIT(
        {
            if(signal(SIGPIPE, host_sigpipe_handler) == SIG_ERR)
                _exit(1);
            if(clover_vm_new(nullptr) != nullptr ||
               !has_sigpipe_handler(host_sigpipe_handler))
                _exit(2);
            clover_vm_config config;
            clover_vm_config_init(&config);
            // Model invalid C input without an out-of-range C++ enum
            // conversion.
            std::underlying_type_t<clover_signal_policy> invalid = 99;
            std::memcpy(&config.signal_policy, &invalid, sizeof(invalid));
            if(clover_vm_new(&config) != nullptr ||
               !has_sigpipe_handler(host_sigpipe_handler))
                _exit(3);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, InvalidArgvDoesNotChangeSignalDisposition)
{
    ASSERT_EXIT(
        {
            if(signal(SIGPIPE, host_sigpipe_handler) == SIG_ERR)
                _exit(1);
            clover_vm_config config;
            clover_vm_config_init(&config);
            config.signal_policy = CLOVER_SIGNALS_INSTALL;
            config.argc = 1;
            if(clover_vm_new(&config) != nullptr ||
               !has_sigpipe_handler(host_sigpipe_handler))
                _exit(2);
            const char *arguments[] = {nullptr};
            config.argv = arguments;
            if(clover_vm_new(&config) != nullptr ||
               !has_sigpipe_handler(host_sigpipe_handler))
                _exit(3);
            arguments[0] = "\xff";
            if(clover_vm_new(&config) != nullptr ||
               !has_sigpipe_handler(host_sigpipe_handler))
                _exit(4);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, CliInstallsSignalPolicyBeforeRunningPython)
{
    ASSERT_EXIT(
        {
            if(signal(SIGPIPE, SIG_DFL) == SIG_ERR)
                _exit(1);
            int pipes[2];
            if(pipe(pipes) != 0)
                _exit(2);
            close(pipes[0]);
            std::string source =
                "import io\nwith io.FileIO(" + std::to_string(pipes[1]) +
                ", 'w', closefd=False) as stream:\n"
                "    try:\n        stream.write(b'x')\n        assert False\n"
                "    except BrokenPipeError:\n        pass\n";
            std::string executable =
                (std::filesystem::path(CL_BUILD_STDLIB_DIR).parent_path() /
                 "src" / "clovervm")
                    .string();
            execl(executable.c_str(), executable.c_str(), "-c", source.c_str(),
                  static_cast<char *>(nullptr));
            _exit(127);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, StandardStreamsUseBorrowedDescriptors)
{
    ASSERT_EXIT(
        {
            FILE *input = std::tmpfile();
            FILE *output = std::tmpfile();
            if(input == nullptr || output == nullptr)
                _exit(1);
            // The first 8 KiB refill ends after the first byte of the euro
            // sign. The next refill also includes a four-byte character.
            const std::string data =
                std::string(8191, 'a') + "\xe2\x82\xac\xf0\x9f\x98\x80\r\nz";
            if(std::fwrite(data.data(), 1, data.size(), input) != data.size() ||
               std::fflush(input) != 0 || lseek(fileno(input), 0, SEEK_SET) < 0)
                _exit(2);
            // tmpfile can reuse a standard descriptor closed by the runner.
            const int input_fd =
                fcntl(fileno(input), F_DUPFD, STDERR_FILENO + 1);
            const int output_fd =
                fcntl(fileno(output), F_DUPFD, STDERR_FILENO + 1);
            std::fclose(input);
            std::fclose(output);
            if(input_fd < 0 || output_fd < 0 ||
               dup2(input_fd, STDIN_FILENO) < 0 ||
               dup2(output_fd, STDOUT_FILENO) < 0)
                _exit(2);
            close(input_fd);
            close(output_fd);
            clover_vm_config config;
            clover_vm_config_init(&config);
            clover_vm *vm = clover_vm_new(&config);
            if(vm == nullptr)
                _exit(3);
            const char *source = R"PY(
import sys
from io import TextIOBase, TextIOWrapper
assert sys.stdin is sys.__stdin__ and sys.stdin.fileno() == 0
assert sys.stdout is sys.__stdout__ and sys.stdout.fileno() == 1
assert sys.stderr is sys.__stderr__ and sys.stderr.fileno() == 2
assert sys.stdin.__class__ is TextIOWrapper and isinstance(sys.stdin, TextIOBase)
assert sys.stdout.__class__ is TextIOWrapper
assert sys.stderr.__class__ is TextIOWrapper
assert sys.stdout.encoding == 'utf-8' and sys.stdout.errors == 'strict'
assert not sys.stdout.write_through and not sys.stderr.write_through
assert not sys.stdout.isatty() and not sys.stdout.line_buffering
assert sys.stderr.line_buffering
assert sys.stdin.read(0) == ''
first = sys.stdin.read(8192)
assert len(first) == 8192 and first[-1] == '\u20ac'
assert first[:-1].strip('a') == ''
assert sys.stdin.readline(1) == '\U0001f600'
assert sys.stdin.readline() == '\r\n'
assert sys.stdin.read(None) == 'z'
assert sys.stdin.read() == ''

class Capture:
    def write(self, text):
        self.text = text
        return len(text)

sys.stdout = Capture()
assert sys.stdout.write('captured') == 8
assert sys.stdout.text == 'captured'
assert sys.__stdout__.write('\u20ac\U0001f600') == 2
assert sys.__stdout__.flush() is None
sys.stdout = sys.__stdout__
assert print('\u20ac', '\U0001f600', sep='|', flush=True) is None
sys.__stdout__.close()
assert sys.__stdout__.closed
try:
    sys.__stdout__.write('closed')
    assert False
except ValueError:
    pass
)PY";
            if(clover_vm_run_string(vm, source, 0, nullptr) != CLOVER_STATUS_OK)
                _exit(4);
            // Check explicit close before destruction and abandonment after
            // destruction, then inspect the bytes written through stdout.
            if(write(STDOUT_FILENO, "!", 1) != 1)
                _exit(5);
            clover_vm_destroy(vm);
            if(lseek(STDIN_FILENO, 0, SEEK_SET) < 0 ||
               lseek(STDOUT_FILENO, 0, SEEK_SET) < 0)
                _exit(6);
            const char expected[] =
                "\xe2\x82\xac\xf0\x9f\x98\x80\xe2\x82\xac|\xf0\x9f\x98\x80\n!";
            char bytes[sizeof(expected) - 1];
            if(read(STDOUT_FILENO, bytes, sizeof(bytes)) != sizeof(bytes) ||
               std::memcmp(bytes, expected, sizeof(bytes)) != 0)
                _exit(7);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, StandardStreamsAllowMissingDescriptors)
{
    ASSERT_EXIT(
        {
            if((close(STDIN_FILENO) < 0 && errno != EBADF) ||
               (close(STDOUT_FILENO) < 0 && errno != EBADF))
                _exit(1);
            clover_vm_config config;
            clover_vm_config_init(&config);
            clover_vm *vm = clover_vm_new(&config);
            if(vm == nullptr)
                _exit(2);
            const auto status = clover_vm_run_string(
                vm,
                "import sys\n"
                "assert sys.stdin is sys.__stdin__ is None\n"
                "assert sys.stdout is sys.__stdout__ is None\n"
                "assert print('discarded', flush=True) is None\n"
                "assert sys.stderr is sys.__stderr__ and sys.stderr.fileno() "
                "== 2\n",
                0, nullptr);
            clover_vm_destroy(vm);
            _exit(status == CLOVER_STATUS_OK ? 0 : 3);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, DestroyFlushesBufferedAndReplacedStandardStreams)
{
    ASSERT_EXIT(
        {
            FILE *output = std::tmpfile();
            if(output == nullptr)
                _exit(1);
            const int output_fd =
                fcntl(fileno(output), F_DUPFD, STDERR_FILENO + 1);
            std::fclose(output);
            if(output_fd < 0 || dup2(output_fd, STDOUT_FILENO) < 0)
                _exit(2);
            close(output_fd);

            clover_vm_config config;
            clover_vm_config_init(&config);
            clover_vm *vm = clover_vm_new(&config);
            if(vm == nullptr ||
               clover_vm_run_string(vm, "print('buffered', end='')", 0,
                                    nullptr) != CLOVER_STATUS_OK ||
               lseek(STDOUT_FILENO, 0, SEEK_CUR) != 0)
                _exit(3);
            clover_vm_destroy(vm);
            if(lseek(STDOUT_FILENO, 0, SEEK_CUR) != 8)
                _exit(4);

            vm = clover_vm_new(&config);
            const char *source = R"PY(
import sys
from io import FileIO
raw = FileIO(1, 'wb', closefd=False)

class ReplacementStderr:
    def flush(self):
        raw.write(b':stderr')

class ReplacementStdout:
    def flush(self):
        raw.write(b':stdout')
        sys.stderr = ReplacementStderr()
        raise ValueError('ignored during shutdown')

sys.stdout = ReplacementStdout()
sys.stderr = None
raise RuntimeError('pending at shutdown')
)PY";
            if(vm == nullptr ||
               clover_vm_run_string(vm, source, 0, nullptr) !=
                   CLOVER_STATUS_ERROR ||
               lseek(STDOUT_FILENO, 0, SEEK_CUR) != 8)
                _exit(5);
            clover_vm_destroy(vm);
            const char expected[] = "buffered:stdout:stderr";
            if(lseek(STDOUT_FILENO, 0, SEEK_CUR) !=
                   static_cast<off_t>(sizeof(expected) - 1) ||
               lseek(STDOUT_FILENO, 0, SEEK_SET) < 0)
                _exit(6);
            char actual[sizeof(expected) - 1];
            if(read(STDOUT_FILENO, actual, sizeof(actual)) != sizeof(actual) ||
               std::memcmp(actual, expected, sizeof(actual)) != 0)
                _exit(7);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(CloverApi, SystemExitMapsTheRequestedCode)
{
    clover_vm_config config;
    clover_vm_config_init(&config);
    clover_vm *vm = clover_vm_new(&config);
    ASSERT_NE(nullptr, vm);

    const struct
    {
        const char *source;
        int code;
    } cases[] = {
        {"raise SystemExit", 0},
        {"raise SystemExit(True)", 1},
        {"raise SystemExit(-7)", -7},
        {"raise SystemExit(2**63)", -1},
        {"raise SystemExit('message')", 1},
        {"class Exit(SystemExit):\n"
         "    @property\n"
         "    def code(self): return 7\n"
         "raise Exit",
         7},
        {"class Exit(SystemExit):\n"
         "    @property\n"
         "    def code(self): raise ValueError\n"
         "raise Exit",
         1},
    };
    for(const auto &test: cases)
    {
        SCOPED_TRACE(test.source);
        int code = 42;
        EXPECT_EQ(CLOVER_STATUS_OK,
                  clover_vm_run_string(vm, test.source, 0, &code));
        EXPECT_EQ(test.code, code);
    }

    int code = 42;
    EXPECT_EQ(CLOVER_STATUS_OK,
              clover_vm_run_string(vm, "assert 1 + 2 == 3", 0, &code));
    EXPECT_EQ(0, code);
    code = 42;
    EXPECT_EQ(CLOVER_STATUS_ERROR,
              clover_vm_run_string(vm, "raise ValueError", 0, &code));
    EXPECT_EQ(1, code);
    code = 42;
    EXPECT_EQ(CLOVER_STATUS_ERROR, clover_vm_run_string(vm, "def", 0, &code));
    EXPECT_EQ(1, code);
    clover_vm_destroy(vm);
}

TEST(CloverApi, SystemExitSkipsUnrequestedCallbacks)
{
    clover_vm_config config;
    clover_vm_config_init(&config);
    clover_vm *vm = clover_vm_new(&config);
    ASSERT_NE(nullptr, vm);

    const char *payload = R"PY(
import sys
sys.rendered_exit = False
class Payload:
    def __str__(self):
        sys.rendered_exit = True
        return 'unexpected rendering'
sys.exit(Payload())
)PY";
    int code = 42;
    testing::internal::CaptureStderr();
    auto status = clover_vm_run_string(vm, payload, 0, &code);
    EXPECT_EQ("", testing::internal::GetCapturedStderr());
    EXPECT_EQ(CLOVER_STATUS_OK, status);
    EXPECT_EQ(1, code);

    const char *descriptor = R"PY(
import sys
sys.read_exit_code = False
class Exit(SystemExit):
    @property
    def code(self):
        sys.read_exit_code = True
        return 7
raise Exit
)PY";
    EXPECT_EQ(CLOVER_STATUS_OK,
              clover_vm_run_string(vm, descriptor, 0, nullptr));
    EXPECT_EQ(
        CLOVER_STATUS_OK,
        clover_vm_run_string(
            vm,
            "import sys\nassert not (sys.rendered_exit or sys.read_exit_code)",
            0, nullptr));
    clover_vm_destroy(vm);
}

TEST(CloverApi, RunFileReturnsSystemExitToTheHost)
{
    std::string path =
        (std::filesystem::temp_directory_path() / "clover-exit-XXXXXX")
            .string();
    int file = mkstemp(path.data());
    ASSERT_GE(file, 0);
    const char source[] = "import sys\nsys.exit(7)\n";
    EXPECT_EQ(sizeof(source) - 1, write(file, source, sizeof(source) - 1));
    EXPECT_EQ(0, close(file));

    clover_vm_config config;
    clover_vm_config_init(&config);
    clover_vm *vm = clover_vm_new(&config);
    EXPECT_NE(nullptr, vm);
    int code = 42;
    EXPECT_EQ(CLOVER_STATUS_OK, clover_vm_run_file(vm, path.c_str(), 0, &code));
    EXPECT_EQ(7, code);
    EXPECT_EQ(0, unlink(path.c_str()));
    code = 42;
    EXPECT_EQ(CLOVER_STATUS_ERROR,
              clover_vm_run_file(vm, path.c_str(), 0, &code));
    EXPECT_EQ(1, code);
    clover_vm_destroy(vm);
}

TEST(CloverApi, SystemExitReportingIsIndependentOfTheExitCodePointer)
{
    clover_vm_config config;
    clover_vm_config_init(&config);
    config.system_exit_output = CLOVER_SYSTEM_EXIT_REPORT;
    clover_vm *vm = clover_vm_new(&config);
    ASSERT_NE(nullptr, vm);
    clover_vm_config_init(&config);

    testing::internal::CaptureStderr();
    const auto status =
        clover_vm_run_string(vm, "raise SystemExit('message')", 0, nullptr);
    EXPECT_EQ("message\n", testing::internal::GetCapturedStderr());
    EXPECT_EQ(CLOVER_STATUS_OK, status);

    int code;
    EXPECT_EQ(CLOVER_STATUS_OK,
              clover_vm_run_string(vm, "assert 1 + 2 == 3", 0, &code));
    EXPECT_EQ(0, code);
    clover_vm_destroy(vm);
}

TEST(CloverApi, CanReportDiagnosticsToWideOrientedProcessStderr)
{
    ASSERT_EXIT(
        {
            std::string path = (std::filesystem::temp_directory_path() /
                                "clover-wide-stderr-XXXXXX")
                                   .string();
            int fd = mkstemp(path.data());
            if(fd < 0)
                _exit(1);
            close(fd);
            FILE *stream = std::freopen(path.c_str(), "w+", stderr);
            unlink(path.c_str());
            if(stream == nullptr ||
               std::setvbuf(stream, nullptr, _IOFBF, BUFSIZ) != 0 ||
               std::fwide(stream, 1) <= 0 ||
               std::fputws(L"earlier\n", stream) < 0)
                _exit(2);

            clover_vm_config config;
            clover_vm_config_init(&config);
            config.system_exit_output = CLOVER_SYSTEM_EXIT_REPORT;
            clover_vm *vm = clover_vm_new(&config);
            int code;
            if(vm == nullptr ||
               clover_vm_run_string(vm,
                                    "import sys\nsys.stderr = None\n"
                                    "raise SystemExit('caf\\u00e9')",
                                    0, &code) != CLOVER_STATUS_OK ||
               code != 1)
                _exit(3);
            if(clover_vm_run_string(
                   vm, "raise ValueError('caf\\u00e9:' + chr(55296) + '!')", 0,
                   &code) != CLOVER_STATUS_ERROR ||
               code != 1 || std::fwide(stream, 0) <= 0)
                _exit(4);
            clover_vm_destroy(vm);

            const char expected[] =
                "earlier\ncaf\xc3\xa9\nValueError: caf\xc3\xa9:\\ud800!\n";
            char actual[sizeof(expected)];
            if(pread(fileno(stream), actual, sizeof(actual), 0) !=
                   sizeof(expected) - 1 ||
               std::memcmp(actual, expected, sizeof(expected) - 1) != 0)
                _exit(5);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}
