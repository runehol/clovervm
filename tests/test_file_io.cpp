#include "builtin_types/file_io.h"
#include "builtin_types/tuple.h"
#include "memory/native_layout_descriptor.h"
#include "object_model/class_object.h"
#include "platform/file_io.h"
#include "test_helpers.h"
#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <optional>
#include <signal.h>
#include <string>
#ifdef __APPLE__
#include <sys/mman.h>
#endif
#include <unistd.h>

using namespace cl;

namespace
{
    class TestFd
    {
    public:
        explicit TestFd(int value) : fd(value) {}
        ~TestFd()
        {
            if(fd >= 0)
                (void)close(fd);
        }
        int release()
        {
            int result = fd;
            fd = -1;
            return result;
        }
        int fd;
    };

    int temporary_fd()
    {
        char path[] = "/tmp/clover-fileio-XXXXXX";
        int fd = mkstemp(path);
        if(fd >= 0)
            (void)unlink(path);
        return fd;
    }

    Value run(test::VmTestContext &context, const std::wstring &source)
    {
        return context.run_file((L"import io\n" + source).c_str());
    }
}  // namespace

TEST(FileIO, SharedLayoutHasFivePythonSlotsAndNoCleanupHook)
{
    EXPECT_EQ(sizeof(RawIOBaseObject), CL_OFFSETOF(FileIOObject, name));
    EXPECT_EQ(sizeof(InlineSlotObject) + 5 * sizeof(Value),
              CL_OFFSETOF(FileIOObject, fd));
    const auto &references =
        native_layout_descriptor_for(NativeLayoutId::FileIO).references;
    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(InlineSlotObject::native_static_reference_count() + 5,
              references.static_reference_count);
    EXPECT_EQ(sizeof(FileIOObject),
              native_layout_descriptor_for(NativeLayoutId::FileIO)
                  .object_size.static_size_in_bytes);
    EXPECT_TRUE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::FileIO, 5));
    EXPECT_FALSE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::FileIO, 6));
}

TEST(IOBase, NativePrefixMetadataAndMostDerivedStorage)
{
    EXPECT_TRUE((std::is_base_of_v<IOBaseObject, RawIOBaseObject>));
    EXPECT_TRUE((std::is_base_of_v<IOBaseObject, BufferedIOBaseObject>));
    EXPECT_TRUE((std::is_base_of_v<RawIOBaseObject, FileIOObject>));
    for(auto layout: {NativeLayoutId::IOBase, NativeLayoutId::RawIOBase,
                      NativeLayoutId::BufferedIOBase})
    {
        const auto &references =
            native_layout_descriptor_for(layout).references;
        EXPECT_TRUE(native_layout_has_inline_slots(layout));
        EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
        EXPECT_EQ(InlineSlotObject::native_static_reference_count() + 1,
                  references.static_reference_count);
        EXPECT_TRUE(native_inline_slot_capacity_is_valid(layout, 1));
        EXPECT_FALSE(native_inline_slot_capacity_is_valid(layout, 2));
    }
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    ClassObject *file =
        context.thread()->class_for_native_layout(NativeLayoutId::FileIO);
    auto selected = select_instance_storage(
        context.thread(),
        TValue<Tuple>::from_value_assumed(file->get_mro_value()), 10);
    ASSERT_FALSE(selected.has_exception());
    EXPECT_EQ(NativeLayoutId::RawIOBase, selected.value().layout);
    EXPECT_EQ(1u, selected.value().inline_slot_capacity);
    EXPECT_EQ(
        context.thread()->class_for_native_layout(NativeLayoutId::RawIOBase),
        selected.value().builtin_provider);
}

TEST(FileIO, SubclassDescriptorOwnershipAndAbandonment)
{
    TestFd owned(temporary_fd());
    TestFd borrowed(temporary_fd());
    TestFd abandoned(temporary_fd());
    ASSERT_GE(owned.fd, 0);
    ASSERT_GE(borrowed.fd, 0);
    ASSERT_GE(abandoned.fd, 0);
    {
        test::VmTestContext context;
        EXPECT_EQ(
            Value::None(),
            run(context,
                L"class Derived(io.FileIO):\n    pass\nio.Derived = Derived\n"
                L"io.f = Derived(" +
                    std::to_wstring(owned.fd) +
                    L")\n"
                    L"io.f.close()\nNone\n"));
        int number = owned.release();
        EXPECT_EQ(-1, fcntl(number, F_GETFD));
        EXPECT_EQ(EBADF, errno);
        EXPECT_EQ(Value::None(),
                  run(context, L"io.f = io.Derived(" +
                                   std::to_wstring(borrowed.fd) +
                                   L", closefd=False)\nio.f.close()\nNone\n"));
        EXPECT_GE(fcntl(borrowed.fd, F_GETFD), 0);
        EXPECT_EQ(Value::None(),
                  run(context, L"io.f = io.Derived(" +
                                   std::to_wstring(abandoned.fd) +
                                   L")\nio.f = None\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_GE(fcntl(abandoned.fd, F_GETFD), 0);
    }
    EXPECT_GE(fcntl(abandoned.fd, F_GETFD), 0);
}

TEST(FileIO, DirectBaseClosePreservesDescriptorButFlushUsesBaseState)
{
    TestFd fd(temporary_fd());
    ASSERT_GE(fd.fd, 0);
    test::VmTestContext context;
    EXPECT_EQ(
        Value::True(),
        run(context, L"io.f = io.FileIO(" + std::to_wstring(fd.fd) +
                         L", closefd=False)\n"
                         L"assert io.f.flush() is None\n"
                         L"io.IOBase.close(io.f)\nassert not io.f.closed\n"
                         L"assert io.f._checkClosed() is None\n"
                         L"assert io.f.read(1) == b''\n"
                         L"assert io.f.readinto(bytearray(1)) == 0\n"
                         L"try:\n    io.f.flush()\n    assert False\nexcept "
                         L"ValueError:\n    pass\nTrue\n"));
    EXPECT_GE(fcntl(fd.fd, F_GETFD), 0);
    EXPECT_EQ(Value::None(),
              run(context, L"io.f.close()\nassert io.f.closed\nNone\n"));
    EXPECT_GE(fcntl(fd.fd, F_GETFD), 0);
}

TEST(FileIO, FailedFlushStillClosesAndCloseErrorWins)
{
    for(const wchar_t *flush_error: {L"ZeroDivisionError", L"StopIteration"})
    {
        for(bool close_error: {false, true})
        {
            TestFd fd(temporary_fd());
            ASSERT_GE(fd.fd, 0);
            test::VmTestContext context;
            ASSERT_EQ(
                Value::None(),
                run(context, L"io.f = io.FileIO(" + std::to_wstring(fd.fd) +
                                 L")\n"
                                 L"io.calls = 0\n"
                                 L"def fail():\n    io.calls += 1\n    " +
                                 (std::wstring(flush_error) == L"StopIteration"
                                      ? L"next(iter(()))\n"
                                      : L"raise ZeroDivisionError('flush')\n") +
                                 L"io.f.flush = fail\nNone\n"));
            int number = fd.release();
            if(close_error)
                ASSERT_EQ(0, close(number));
            std::wstring check_errno =
                close_error ? L"    assert error.errno == " +
                                  std::to_wstring(EBADF) + L"\n"
                : std::wstring(flush_error) == L"StopIteration"
                    ? L"    assert error.args == ()\n"
                    : L"    assert str(error) == 'flush'\n";
            EXPECT_EQ(
                Value::True(),
                run(context,
                    std::wstring(
                        L"try:\n    io.f.close()\n    assert False\nexcept ") +
                        (close_error ? L"OSError" : flush_error) +
                        L" as error:\n" + check_errno +
                        L"assert io.f.closed\n"
                        L"try:\n    io.IOBase.flush(io.f)\n    assert "
                        L"False\nexcept ValueError:\n    pass\n"
                        L"assert io.f.close() is None\nassert io.calls == "
                        L"1\nTrue\n"));
            EXPECT_EQ(-1, fcntl(number, F_GETFD));
            EXPECT_EQ(EBADF, errno);
        }
    }
}

TEST(FileIO, FailedFlushDetachesBorrowedDescriptorWithoutClosingIt)
{
    for(const wchar_t *flush_error: {L"ZeroDivisionError", L"StopIteration"})
    {
        TestFd fd(temporary_fd());
        ASSERT_GE(fd.fd, 0);
        test::VmTestContext context;
        EXPECT_EQ(Value::True(),
                  run(context,
                      L"io.f = io.FileIO(" + std::to_wstring(fd.fd) +
                          L", closefd=False)\n"
                          L"io.calls = 0\n"
                          L"def fail():\n    io.calls += 1\n    " +
                          (std::wstring(flush_error) == L"StopIteration"
                               ? L"next(iter(()))\n"
                               : L"raise ZeroDivisionError('flush')\n") +
                          L"io.f.flush = fail\n"
                          L"try:\n    io.f.close()\n    assert False\nexcept " +
                          std::wstring(flush_error) +
                          L":\n    pass\n"
                          L"assert io.f.closed\n"
                          L"try:\n    io.IOBase.flush(io.f)\n    assert "
                          L"False\nexcept ValueError:\n    pass\n"
                          L"assert io.f.close() is None\nassert io.calls == "
                          L"1\nTrue\n"));
        EXPECT_GE(fcntl(fd.fd, F_GETFD), 0);
        char byte;
        EXPECT_EQ(0, read(fd.fd, &byte, 1));
    }
}

TEST(FileIO, ReentrantFlushCloseDoesNotCloseReusedDescriptor)
{
    TestFd fd(temporary_fd());
    TestFd replacement(temporary_fd());
    ASSERT_GE(fd.fd, 0);
    ASSERT_GE(replacement.fd, 0);
    test::VmTestContext context;
    EXPECT_EQ(Value::None(),
              run(context, L"io.f = io.FileIO(" + std::to_wstring(fd.fd) +
                               L")\n"
                               L"def noop():\n    pass\n"
                               L"def flush():\n    io.f.flush = noop\n "
                               L"   io.f.close()\n"
                               L"io.f.flush = flush\nio.f.close()\nNone\n"));
    int number = fd.release();
    EXPECT_EQ(-1, fcntl(number, F_GETFD));
    TestFd reused(dup2(replacement.fd, number));
    ASSERT_EQ(number, reused.fd);
    EXPECT_EQ(Value::None(), run(context, L"io.f.close()\n"));
    EXPECT_GE(fcntl(number, F_GETFD), 0);
}

TEST(FileIO, BorrowingAndOwningDescriptors)
{
    TestFd fd(temporary_fd());
    ASSERT_GE(fd.fd, 0);
    test::VmTestContext context;
    std::wstring number = std::to_wstring(fd.fd);
    EXPECT_EQ(
        Value::True(),
        run(context, L"import io\nio.f = io.FileIO(" + number +
                         L", 'r+', closefd=False)\n"
                         L"assert io.f.fileno() == " +
                         number +
                         L"\nassert not io.f.closefd\nio.f.close()\nassert "
                         L"io.f.closed\nTrue\n"));
    EXPECT_GE(fcntl(fd.fd, F_GETFD), 0);
    int owned = fd.release();
    EXPECT_EQ(Value::True(),
              run(context, L"io.f = io.FileIO(" + number +
                               L", 'r+')\n"
                               L"assert io.f.closefd\nio.f.close()\nassert "
                               L"io.f.closed\nio.f.close()\nTrue\n"));
    errno = 0;
    EXPECT_EQ(-1, fcntl(owned, F_GETFD));
    EXPECT_EQ(EBADF, errno);
}

TEST(FileIO, FailedConstructionPreservesCallerDescriptorAndRollsBackNewOpen)
{
    TestFd directory(open(".", O_RDONLY));
    ASSERT_GE(directory.fd, 0);
    test::VmTestContext context;
    EXPECT_EQ(Value::True(),
              run(context, L"import io\ntry:\n    io.FileIO(" +
                               std::to_wstring(directory.fd) +
                               L")\n    assert False\nexcept IsADirectoryError "
                               L"as e:\n    assert e.filename == " +
                               std::to_wstring(directory.fd) + L"\nTrue\n"));
    EXPECT_GE(fcntl(directory.fd, F_GETFD), 0);
    int candidate = dup(directory.fd);
    ASSERT_GE(candidate, 0);
    ASSERT_EQ(0, close(candidate));
    EXPECT_EQ(Value::True(),
              run(context,
                  L"try:\n    io.FileIO('.')\n    assert False\nexcept "
                  L"IsADirectoryError:\n    pass\nTrue\n"));
    EXPECT_EQ(-1, fcntl(candidate, F_GETFD));
}

TEST(FileIO, CloseFailureDetachesAndCannotCloseReusedDescriptor)
{
    TestFd fd(temporary_fd());
    TestFd replacement(temporary_fd());
    ASSERT_GE(fd.fd, 0);
    ASSERT_GE(replacement.fd, 0);
    test::VmTestContext context;
    EXPECT_EQ(Value::None(),
              run(context, L"import io\nio.f = io.FileIO(" +
                               std::to_wstring(fd.fd) + L")\nNone\n"));
    int number = fd.release();
    ASSERT_EQ(0, close(number));
    EXPECT_EQ(
        Value::True(),
        run(context,
            L"try:\n    io.f.close()\n    assert False\nexcept OSError as "
            L"e:\n    assert e.errno == 9\nassert io.f.closed\nTrue\n"));
    TestFd reused(dup2(replacement.fd, number));
    ASSERT_EQ(number, reused.fd);
    EXPECT_EQ(Value::None(), run(context, L"io.f.close()\n"));
    EXPECT_GE(fcntl(reused.fd, F_GETFD), 0);
}

TEST(FileIO, AbandonmentDoesNotCloseAtReclamationOrVMTeardown)
{
    TestFd fd(temporary_fd());
    ASSERT_GE(fd.fd, 0);
    {
        test::VmTestContext context;
        EXPECT_EQ(Value::None(), run(context, L"import io\nio.f = io.FileIO(" +
                                                  std::to_wstring(fd.fd) +
                                                  L")\nio.f = None\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_GE(fcntl(fd.fd, F_GETFD), 0);
        // Also leave a reachable owning stream for the VM teardown case.
        EXPECT_EQ(Value::None(),
                  run(context, L"io.f = io.FileIO(" + std::to_wstring(fd.fd) +
                                   L")\nNone\n"));
    }
    EXPECT_GE(fcntl(fd.fd, F_GETFD), 0);
}

TEST(FileIO, NonblockingAndShortPipeTransfers)
{
    int pipes[2];
    ASSERT_EQ(0, pipe(pipes));
    TestFd read_end(pipes[0]);
    TestFd write_end(pipes[1]);
    ASSERT_EQ(0, fcntl(read_end.fd, F_SETFL, O_NONBLOCK));
    ASSERT_EQ(0, fcntl(write_end.fd, F_SETFL, O_NONBLOCK));
    test::VmTestContext context;
    EXPECT_EQ(
        Value::True(),
        run(context,
            L"import io\nio.r = io.FileIO(" + std::to_wstring(read_end.fd) +
                L", closefd=False)\n"
                L"io.w = io.FileIO(" +
                std::to_wstring(write_end.fd) +
                L", 'w', closefd=False)\n"
                L"assert io.r.read(8) is None\nassert not io.r.seekable()\n"
                L"assert io.w.write(b'abc') == 3\nassert io.r.read(8) == "
                L"b'abc'\n"
                L"try:\n    io.r.seek(0)\n    assert False\nexcept OSError:\n  "
                L"  "
                L"pass\nTrue\n"));
    char fill[4096] = {};
    while(write(write_end.fd, fill, sizeof(fill)) > 0)
    {
    }
    ASSERT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
    EXPECT_EQ(Value::True(),
              run(context, L"assert io.w.write(b'x') is None\nTrue\n"));
    // Empty the pipe, then request more than its capacity in one raw write.
    char drain[65536];
    while(read(read_end.fd, drain, sizeof(drain)) > 0)
    {
    }
    EXPECT_EQ(Value::True(),
              run(context,
                  L"data = b'x'\nfor i in range(20):\n    data = data + "
                  L"data\nn = io.w.write(data)\nassert "
                  L"0 < n < len(data)\nio.r.close()\nio.w.close()\nTrue\n"));
    EXPECT_GE(fcntl(read_end.fd, F_GETFD), 0);
    EXPECT_GE(fcntl(write_end.fd, F_GETFD), 0);
}

#ifdef __APPLE__
TEST(FileIO, PlatformReadCapsOversizedMacOSRequest)
{
    TestFd descriptor(open("/dev/null", O_RDONLY));
    ASSERT_GE(descriptor.fd, 0);
    size_t size = static_cast<size_t>(INT_MAX) + 1;
    // Reserve valid address space without touching its pages. /dev/null writes
    // no data, so this checks the OS count limit without physical allocation.
    void *buffer = mmap(nullptr, size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANON, -1, 0);
    ASSERT_NE(MAP_FAILED, buffer);
    FileResult result = platform_file_read(descriptor.fd, buffer, size);
    EXPECT_EQ(0, result.error);
    EXPECT_EQ(0, result.value);
    EXPECT_EQ(0, munmap(buffer, size));
}
#endif

static void check_read_into_preserves_short_results_and_borrowed_storage(
    std::optional<SafepointAction> action)
{
    int descriptors[2];
    ASSERT_EQ(0, pipe(descriptors));
    TestFd reader(descriptors[0]);
    TestFd writer(descriptors[1]);
    ASSERT_EQ(0, fcntl(reader.fd, F_SETFL, O_NONBLOCK));
    test::VmTestContext context;
    if(action)
        context.vm().start_forcing_safepoints(*action);
    ASSERT_EQ(Value::None(),
              run(context, L"io.reader = io.FileIO(" +
                               std::to_wstring(reader.fd) +
                               L", closefd=False)\n"
                               L"io.buffer = bytearray(b'XXXXX')\n"
                               L"assert io.reader.readinto(io.buffer) is None\n"
                               L"assert io.buffer == b'XXXXX'\nNone\n"));
    ASSERT_EQ(2, write(writer.fd, "AB", 2));
    EXPECT_EQ(Value::None(),
              run(context,
                  L"assert io.reader.readinto(bytearray()) == 0\n"
                  L"assert io.reader.readinto(io.buffer) == 2\n"
                  L"assert len(io.buffer) == 5 and io.buffer == b'ABXXX'\n"
                  L"assert io.reader.readinto(io.buffer) is None\n"
                  L"assert io.buffer == b'ABXXX'\nNone\n"));
    EXPECT_EQ(Value::None(), run(context, L"io.buffer.extend(b'YZ')\nassert "
                                          L"io.buffer == b'ABXXXYZ'\nNone\n"));
    ASSERT_EQ(0, close(writer.release()));
    EXPECT_EQ(
        Value::None(),
        run(context,
            L"assert io.reader.readinto(io.buffer) == 0\n"
            L"assert io.buffer == b'ABXXXYZ'\nio.reader.close()\nNone\n"));
    EXPECT_GE(fcntl(reader.fd, F_GETFD), 0);
}

TEST(FileIO, ReadIntoPreservesShortResultsAndBorrowedStorage)
{
    check_read_into_preserves_short_results_and_borrowed_storage(std::nullopt);
}

TEST(HeavyFileIO, ReadIntoPreservesShortResultsAndBorrowedStorage)
{
    check_read_into_preserves_short_results_and_borrowed_storage(
        SafepointAction::ExplicitFullCollection);
}

TEST(FileIO, ReadIntoReportsExternalCloseEvenForEmptyDestination)
{
    TestFd descriptor(temporary_fd());
    ASSERT_GE(descriptor.fd, 0);
    test::VmTestContext context;
    ASSERT_EQ(Value::None(), run(context, L"io.reader = io.FileIO(" +
                                              std::to_wstring(descriptor.fd) +
                                              L", closefd=False)\nNone\n"));
    ASSERT_EQ(0, close(descriptor.release()));
    EXPECT_EQ(
        Value::None(),
        run(context,
            L"for buffer in (bytearray(), bytearray(b'XXXXX')):\n"
            L"    try:\n        io.reader.readinto(buffer)\n        assert "
            L"False\n"
            L"    except OSError as error:\n        assert error.errno == " +
                std::to_wstring(EBADF) +
                L"\n"
                L"    assert buffer == b'' or buffer == b'XXXXX'\n"
                L"assert not io.reader.closed\nio.reader.close()\nNone\n"));
}

static void check_read_all_returns_available_pipe_data_or_none_before_eof(
    std::optional<SafepointAction> action)
{
    int descriptors[2];
    ASSERT_EQ(0, pipe(descriptors));
    TestFd reader(descriptors[0]);
    TestFd writer(descriptors[1]);
    ASSERT_EQ(0, fcntl(reader.fd, F_SETFL, O_NONBLOCK));
    test::VmTestContext context;
    if(action)
        context.vm().start_forcing_safepoints(*action);
    ASSERT_EQ(Value::None(),
              run(context, L"io.reader = io.FileIO(" +
                               std::to_wstring(reader.fd) +
                               L", closefd=False)\n"
                               L"assert io.reader.readall() is None\nNone\n"));
    ASSERT_EQ(3, write(writer.fd, "ABC", 3));
    EXPECT_EQ(Value::None(),
              run(context, L"assert io.reader.readall() == b'ABC'\n"
                           L"assert io.reader.readall() is None\nNone\n"));
    ASSERT_EQ(2, write(writer.fd, "DE", 2));
    EXPECT_EQ(Value::None(),
              run(context,
                  L"assert io.RawIOBase.readall(io.reader) == b'DE'\n"
                  L"assert io.RawIOBase.readall(io.reader) is None\nNone\n"));
    ASSERT_EQ(0, close(writer.release()));
    EXPECT_EQ(Value::None(),
              run(context, L"assert io.reader.readall() == b''\n"
                           L"assert io.RawIOBase.readall(io.reader) == "
                           L"b''\nio.reader.close()\nNone\n"));
    EXPECT_GE(fcntl(reader.fd, F_GETFD), 0);
}

TEST(FileIO, ReadAllReturnsAvailablePipeDataOrNoneBeforeEOF)
{
    check_read_all_returns_available_pipe_data_or_none_before_eof(std::nullopt);
}

TEST(HeavyFileIO, ReadAllReturnsAvailablePipeDataOrNoneBeforeEOF)
{
    check_read_all_returns_available_pipe_data_or_none_before_eof(
        SafepointAction::ExplicitFullCollection);
}

static void
check_nonblocking_pipe_and_explicit_close(std::optional<SafepointAction> action)
{
    int descriptors[2];
    ASSERT_EQ(0, pipe(descriptors));
    TestFd reader(descriptors[0]);
    TestFd writer(descriptors[1]);
    ASSERT_EQ(0, fcntl(reader.fd, F_SETFL, O_NONBLOCK));
    test::VmTestContext context;
    if(action)
        context.vm().start_forcing_safepoints(*action);
    ASSERT_EQ(
        Value::None(),
        run(context,
            L"io.raw = io.FileIO(" + std::to_wstring(reader.fd) +
                L", closefd=False)\n"
                L"io.reader = io.BufferedReader(io.raw, 4)\n"
                L"assert io.reader.read(2) is None\n"
                L"assert io.reader.read1(2) == b''\n"
                L"assert io.reader.peek() == b''\n"
                L"assert io.reader.readinto(bytearray(2)) is None\n"
                L"assert io.reader.readinto1(bytearray(2)) is None\nNone\n"));
    ASSERT_EQ(3, write(writer.fd, "ABC", 3));
    EXPECT_EQ(Value::None(),
              run(context, L"assert io.reader.read(1) == b'A'\n"
                           L"assert io.reader.peek() == b'BC'\n"
                           L"assert io.reader.read(5) == b'BC'\n"
                           L"assert io.reader.read() is None\nNone\n"));
    ASSERT_EQ(2, write(writer.fd, "DE", 2));
    EXPECT_EQ(Value::None(),
              run(context, L"io.destination = bytearray(b'....')\n"
                           L"assert io.reader.readinto1(io.destination) == 2\n"
                           L"assert io.destination == b'DE..'\nNone\n"));
    ASSERT_EQ(0, close(writer.release()));
    EXPECT_EQ(Value::None(),
              run(context, L"assert io.reader.read(2) == b''\n"
                           L"assert io.reader.read() == b''\n"
                           L"io.reader.close()\nassert io.reader.closed and "
                           L"io.raw.closed\nNone\n"));
    EXPECT_GE(fcntl(reader.fd, F_GETFD), 0);
}

TEST(BufferedReader, NonblockingPipeAndExplicitClose)
{
    check_nonblocking_pipe_and_explicit_close(std::nullopt);
}

TEST(HeavyBufferedReader, NonblockingPipeAndExplicitClose)
{
    check_nonblocking_pipe_and_explicit_close(
        SafepointAction::ExplicitFullCollection);
}

TEST(BufferedReader, AbandonmentDoesNotCloseOwnedDescriptor)
{
    TestFd descriptor(temporary_fd());
    ASSERT_GE(descriptor.fd, 0);
    {
        test::VmTestContext context;
        EXPECT_EQ(Value::None(),
                  run(context, L"io.reader = io.BufferedReader(io.FileIO(" +
                                   std::to_wstring(descriptor.fd) +
                                   L"))\n"
                                   L"del io.reader\nNone\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_GE(fcntl(descriptor.fd, F_GETFD), 0);
    }
    EXPECT_GE(fcntl(descriptor.fd, F_GETFD), 0);
}

static void check_nonblocking_pipe_preserves_accepted_suffix(
    std::optional<SafepointAction> action)
{
    int descriptors[2];
    ASSERT_EQ(0, pipe(descriptors));
    TestFd reader(descriptors[0]);
    TestFd writer(descriptors[1]);
    ASSERT_EQ(0, fcntl(reader.fd, F_SETFL, O_NONBLOCK));
    ASSERT_EQ(0, fcntl(writer.fd, F_SETFL, O_NONBLOCK));
    char block[1024] = {};
    ssize_t filled;
    do
    {
        filled = write(writer.fd, block, sizeof(block));
    }
    while(filled > 0);
    ASSERT_EQ(-1, filled);
    ASSERT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
    test::VmTestContext context;
    if(action)
        context.vm().start_forcing_safepoints(*action);
    ASSERT_EQ(Value::None(),
              run(context,
                  L"io.raw = io.FileIO(" + std::to_wstring(writer.fd) +
                      L", 'wb', closefd=False)\n"
                      L"io.writer = io.BufferedWriter(io.raw, 4)\n"
                      L"assert io.writer.write(b'ab') == 2\n"
                      L"try:\n    io.writer.write(b'cdefg')\n    assert False\n"
                      L"except BlockingIOError as error:\n    assert "
                      L"error.characters_written == 2\n"
                      L"try:\n    io.writer.flush()\n    assert False\n"
                      L"except BlockingIOError as error:\n    assert "
                      L"error.characters_written == 0\nNone\n"));
    ssize_t drained;
    do
    {
        drained = read(reader.fd, block, sizeof(block));
    }
    while(drained > 0);
    ASSERT_EQ(-1, drained);
    ASSERT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
    EXPECT_EQ(Value::None(),
              run(context, L"io.writer.flush()\n"
                           L"assert io.writer.write(b'efg') == 3\n"
                           L"io.writer.close()\nassert io.writer.closed and "
                           L"io.raw.closed\nNone\n"));
    char output[16] = {};
    ASSERT_EQ(7, read(reader.fd, output, sizeof(output)));
    EXPECT_EQ(std::string("abcdefg"), std::string(output, 7));
    EXPECT_GE(fcntl(writer.fd, F_GETFD), 0);
}

TEST(BufferedWriter, NonblockingPipePreservesAcceptedSuffix)
{
    check_nonblocking_pipe_preserves_accepted_suffix(std::nullopt);
}

TEST(HeavyBufferedWriter, NonblockingPipePreservesAcceptedSuffix)
{
    check_nonblocking_pipe_preserves_accepted_suffix(
        SafepointAction::ExplicitFullCollection);
}

TEST(BufferedWriter, AbandonmentDoesNotFlushOrCloseOwnedDescriptor)
{
    TestFd descriptor(temporary_fd());
    ASSERT_GE(descriptor.fd, 0);
    {
        test::VmTestContext context;
        EXPECT_EQ(Value::None(),
                  run(context, L"io.writer = io.BufferedWriter(io.FileIO(" +
                                   std::to_wstring(descriptor.fd) +
                                   L", 'wb'), 4)\n"
                                   L"assert io.writer.write(b'ab') == 2\n"
                                   L"del io.writer\nNone\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_GE(fcntl(descriptor.fd, F_GETFD), 0);
        EXPECT_EQ(0, lseek(descriptor.fd, 0, SEEK_CUR));
    }
    EXPECT_GE(fcntl(descriptor.fd, F_GETFD), 0);
    EXPECT_EQ(0, lseek(descriptor.fd, 0, SEEK_CUR));
}

TEST(TextIOWrapper, ReadsFromLivePipeAndLeavesBorrowedDescriptorOpen)
{
    ASSERT_EXIT(
        {
            alarm(5);
            int descriptors[2];
            if(pipe(descriptors) != 0)
                _exit(1);
            TestFd reader(descriptors[0]);
            TestFd writer(descriptors[1]);
            // The first read1 must end in the middle of the UTF-8 sequence.
            // Keep the write end open throughout both VM reads.
            test::VmTestContext context;
            std::wstring fd = std::to_wstring(reader.fd);
            if(write(writer.fd, "\xe2", 1) != 1 ||
               run(context, L"io.raw = io.FileIO(" + fd +
                                L", 'rb', closefd=False)\n"
                                L"io.binary = io.BufferedReader(io.raw, 1)\n"
                                L"assert io.binary.peek(1) == b'\\xe2'\n"
                                L"io.text = io.TextIOWrapper(io.binary, "
                                L"newline='\\r\\n')\n"
                                L"True\n") != Value::True())
                _exit(2);
            if(write(writer.fd, "\x82\xac\r\nx\r", 6) != 6 ||
               run(context, L"assert io.text.read(1) == '\\u20ac'\n"
                            L"assert io.text.readline() == '\\r\\n'\n"
                            L"assert io.text.read(2) == 'x\\r'\n"
                            L"io.text.close()\n"
                            L"assert io.text.closed and io.raw.closed\n"
                            L"True\n") != Value::True())
                _exit(3);
            if(fcntl(reader.fd, F_GETFD) < 0)
                _exit(4);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(TextIOWrapper, ClosesOwnedDescriptorAfterFlushError)
{
    ASSERT_EXIT(
        {
            alarm(5);
            if(signal(SIGPIPE, SIG_IGN) == SIG_ERR)
                _exit(1);
            int descriptors[2];
            if(pipe(descriptors) != 0)
                _exit(2);
            close(descriptors[0]);
            test::VmTestContext context;
            if(run(context,
                   L"raw = io.FileIO(" + std::to_wstring(descriptors[1]) +
                       L", 'wb')\n"
                       L"text = io.TextIOWrapper(io.BufferedWriter(raw, 4))\n"
                       L"assert text.write('\\u20ac') == 1\n"
                       L"try:\n"
                       L"    text.close()\n"
                       L"    assert False\n"
                       L"except BrokenPipeError:\n"
                       L"    pass\n"
                       L"assert text.closed and raw.closed\n"
                       L"assert text.close() is None\n"
                       L"True\n") != Value::True())
                _exit(3);
            if(fcntl(descriptors[1], F_GETFD) != -1 || errno != EBADF)
                _exit(4);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(IOOpen, ClosesDescriptorAndPreservesSetupErrorAtEachStage)
{
    for(const wchar_t *stage: {L"unbuffered", L"buffer", L"text", L"metadata"})
    {
        SCOPED_TRACE(std::wstring(stage));
        test::VmTestContext context;
        Value result = run(context, std::wstring(L"stage = '") + stage + LR"PY('
import _textio

descriptor = None
failure = LookupError('setup')

class FailingCloseFile(io.FileIO):
    def close(self):
        io.FileIO.close(self)
        raise OSError('cleanup')

def open_raw(path, mode, closefd):
    global descriptor
    cls = FailingCloseFile if stage == 'buffer' else io.FileIO
    raw = cls(path, mode, closefd)
    descriptor = raw.fileno()
    return raw

def fail_buffer(raw, size):
    raise failure

def record_buffer(raw, size):
    global descriptor
    descriptor = raw.fileno()
    return io.BufferedWriter(raw, size)

def fail_text(buffer, *options):
    raise failure

class FailMode(io.TextIOWrapper):
    @property
    def mode(self):
        return None

    @mode.setter
    def mode(self, value):
        raise failure

def fail_mode(buffer, *options):
    global descriptor
    descriptor = buffer.fileno()
    return FailMode(buffer, *options)

if stage == 'unbuffered' or stage == 'buffer':
    _textio.FileIO = open_raw
if stage == 'buffer':
    _textio.BufferedWriter = fail_buffer
elif stage == 'text':
    _textio.BufferedWriter = record_buffer
    _textio.TextIOWrapper = fail_text
elif stage == 'metadata':
    _textio.TextIOWrapper = fail_mode

try:
    with open('/dev/null', 'w', buffering=0 if stage == 'unbuffered' else -1):
        pass
except ValueError:
    assert stage == 'unbuffered'
except LookupError as error:
    assert stage != 'unbuffered' and error is failure
else:
    assert False
descriptor
)PY");
        ASSERT_TRUE(result.is_smi());
        errno = 0;
        EXPECT_EQ(-1, fcntl(static_cast<int>(result.get_smi()), F_GETFD));
        EXPECT_EQ(EBADF, errno);
    }
}

TEST(TextIOWrapper, ConstructorCallbackCannotReplaceAnAttachedBuffer)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::True(), run(context, LR"(
first = io.BufferedReader(io.FileIO('/dev/null'))
second = io.BufferedReader(io.FileIO('/dev/null'))
text = io.TextIOWrapper.__new__(io.TextIOWrapper)

class Flag:
    def __bool__(self):
        text.__init__(first)
        return False

try:
    text.__init__(second, line_buffering=Flag())
    assert False
except ValueError:
    pass
assert text.buffer is first
text.close()
assert first.closed and not second.closed
second.close()
True
)"));
}

TEST(FileIO, PathOpenIsNonInheritable)
{
    test::VmTestContext context;
    Value fd =
        run(context,
            L"import io\nio.f = io.FileIO('CMakeLists.txt')\nio.f.fileno()\n");
    ASSERT_TRUE(fd.is_smi());
    EXPECT_NE(0, fcntl(static_cast<int>(fd.get_smi()), F_GETFD) & FD_CLOEXEC);
    EXPECT_EQ(Value::None(), run(context, L"io.f.close()\n"));
}

TEST(Tempfile, MkstempDescriptorIsNonInheritable)
{
    test::VmTestContext context;
    Value result = run(context, LR"(
import os
import tempfile
result = tempfile.mkstemp()
os.unlink(result[1])
result[0]
)");
    ASSERT_TRUE(result.is_smi());
    TestFd fd(static_cast<int>(result.get_smi()));
    int flags = fcntl(fd.fd, F_GETFD);
    ASSERT_GE(flags, 0);
    EXPECT_NE(flags & FD_CLOEXEC, 0);
}

TEST(FileIO, UsesHostSignalPolicyAndReportsBrokenPipeWhenIgnored)
{
    // Set policy only in the test child. FileIO and VM construction must not
    // install a signal handler or introduce per-write masking.
    ASSERT_EXIT(
        {
            if(signal(SIGPIPE, SIG_DFL) == SIG_ERR)
                _exit(1);
            {
                test::VmTestContext context;
                struct sigaction action;
                if(sigaction(SIGPIPE, nullptr, &action) != 0 ||
                   action.sa_handler != SIG_DFL)
                    _exit(2);
            }
            if(signal(SIGPIPE, SIG_IGN) == SIG_ERR)
                _exit(3);
            int pipes[2];
            if(pipe(pipes) != 0)
                _exit(4);
            close(pipes[0]);
            {
                test::VmTestContext context;
                Value result = run(
                    context, L"io.f = io.FileIO(" + std::to_wstring(pipes[1]) +
                                 L", 'w', closefd=False)\n"
                                 L"try:\n    io.f.write(b'x')\n    assert "
                                 L"False\nexcept BrokenPipeError as e:\n    "
                                 L"assert e.errno == 32\nio.f.close()\nTrue\n");
                if(result != Value::True())
                    _exit(5);
            }
            struct sigaction action;
            if(sigaction(SIGPIPE, nullptr, &action) != 0 ||
               action.sa_handler != SIG_IGN)
                _exit(6);
            close(pipes[1]);
            _exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}
