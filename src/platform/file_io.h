#ifndef CL_PLATFORM_FILE_IO_H
#define CL_PLATFORM_FILE_IO_H

#include <cstddef>
#include <cstdint>
#include <span>

namespace cl
{
    enum FileAccess : uint8_t
    {
        FileReadable = 1,
        FileWritable = 2,
        FileAppending = 4,
        FileCreating = 8,
        FileExclusive = 16,
        FileTruncating = 32,
    };

    // Unchecked OS operations: error is captured before any cleanup. These
    // helpers neither allocate VM objects nor set pending Python exceptions.
    struct FileResult
    {
        int64_t value;
        int error;
    };

    FileResult platform_file_open(const char *path, uint8_t access);
    FileResult platform_file_validate(int fd);
    bool platform_file_isatty(int fd);
    FileResult platform_file_read(int fd, void *data, size_t size);
    FileResult platform_file_write(int fd, const void *data, size_t size);
    bool platform_file_seek_whence_is_valid(int whence);
    FileResult platform_file_seek(int fd, int64_t offset, int whence);
    FileResult platform_file_close(int fd);

    // Best-effort diagnostics to the host's stderr, independent of its
    // stdio orientation.
    void write_process_stderr(std::span<const uint8_t> bytes);
}  // namespace cl

#endif  // CL_PLATFORM_FILE_IO_H
