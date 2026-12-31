#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <clovervm/native_module.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static clover_handle raise_errno(clover_context *ctx, int error,
                                 clover_handle path)
{
    return clover_raise_os_error(ctx, error, strerror(error), path,
                                 clover_none(ctx));
}

static char *copy_path(clover_context *ctx, clover_handle path)
{
    size_t size;
    if(clover_string_as_utf8(ctx, path, NULL, 0, &size) != CLOVER_STATUS_OK)
        return NULL;
    char *buffer = malloc(size + 1);
    if(buffer == NULL)
    {
        (void)raise_errno(ctx, ENOMEM, path);
        return NULL;
    }
    if(clover_string_as_utf8(ctx, path, buffer, size + 1, &size) !=
       CLOVER_STATUS_OK)
    {
        free(buffer);
        return NULL;
    }
    if(memchr(buffer, '\0', size) != NULL)
    {
        free(buffer);
        (void)clover_raise_value_error(ctx, "embedded null character");
        return NULL;
    }
    return buffer;
}

static int open_exclusive(const char *path)
{
    int fd;
    do
    {
        fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                  0600);
    }
    while(fd < 0 && errno == EINTR);
    return fd;
}

static clover_handle create_file(clover_context *ctx, clover_handle path)
{
    char *buffer = copy_path(ctx, path);
    if(buffer == NULL)
        return clover_propagate_error(ctx);
    int fd = open_exclusive(buffer);
    int error = errno;
    free(buffer);
    if(fd < 0)
        return raise_errno(ctx, error, path);
    return clover_int_from_int64(ctx, fd);
}

static clover_handle close_fd(clover_context *ctx, clover_handle descriptor)
{
    int64_t fd;
    if(clover_int_as_int64(ctx, descriptor, &fd) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);
    if(fd < 0 || fd > INT_MAX)
        return clover_raise_value_error(ctx, "invalid file descriptor");

    // A failed close may have already released the descriptor.
    if(close((int)fd) < 0)
    {
        int error = errno;
        return raise_errno(ctx, error, clover_none(ctx));
    }
    return clover_none(ctx);
}

static clover_handle probe_file(clover_context *ctx, clover_handle path)
{
    char *buffer = copy_path(ctx, path);
    if(buffer == NULL)
        return clover_propagate_error(ctx);
    int fd = open_exclusive(buffer);
    if(fd < 0)
    {
        int error = errno;
        free(buffer);
        return raise_errno(ctx, error, path);
    }

    ssize_t written;
    do
    {
        written = write(fd, "x", 1);
    }
    while(written < 0 && errno == EINTR);
    int error = 0;
    if(written != 1)
        error = written < 0 ? errno : EIO;

    // The descriptor may already have been released even if close fails.
    if(close(fd) < 0 && error == 0)
        error = errno;
    if(unlink(buffer) < 0 && error == 0)
        error = errno;
    free(buffer);
    if(error != 0)
        return raise_errno(ctx, error, path);
    return clover_none(ctx);
}

CL_NATIVE_MODULE_EXPORT clover_status clover_module_init__tempfile(
    clover_context *ctx, clover_native_module_builder *builder)
{
    (void)ctx;
    if(clover_module_add_function_1(builder, "_create_file", create_file,
                                    "Create a private file exclusively.") !=
       CLOVER_STATUS_OK)
        return CLOVER_STATUS_ERROR;
    if(clover_module_add_function_1(builder, "_close_fd", close_fd,
                                    "Close an unadopted descriptor.") !=
       CLOVER_STATUS_OK)
        return CLOVER_STATUS_ERROR;
    return clover_module_add_function_1(
        builder, "_probe_file", probe_file,
        "Create, write, and remove a probe file.");
}
