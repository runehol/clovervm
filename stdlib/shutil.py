"""High-level file operations."""

import _os
import io
import os
import stat


__all__ = ["copyfileobj", "copyfile", "copymode", "copy", "Error", "SameFileError",
           "SpecialFileError", "which"]

COPY_BUFSIZE = 256 * 1024


class Error(OSError):
    pass


class SameFileError(Error):
    pass


class SpecialFileError(OSError):
    pass


def copyfileobj(fsrc, fdst, length=0):
    """Copy data from the current source position to the destination."""
    if not length:
        length = COPY_BUFSIZE

    read = fsrc.read
    write = fdst.write
    while chunk := read(length):
        write(chunk)


def _check_path(path):
    if not isinstance(path, str):
        raise TypeError("shutil requires string paths")
    # The POSIX os helpers pass UTF-8 paths to C string APIs.
    if str.find(path, "\x00") != -1:
        raise ValueError("embedded null character in path")


def _samefile(src, dst):
    try:
        return os.path.samefile(src, dst)
    except OSError:
        return False


def _check_fifo(path):
    try:
        mode = os.stat(path)[stat.ST_MODE]
    except OSError:
        return
    if stat.S_ISFIFO(mode):
        raise SpecialFileError("".join(("`", str(path), "` is a named pipe")))


def copyfile(src, dst, *, follow_symlinks=True):
    """Copy file contents between POSIX string paths and return dst.

    With follow_symlinks=False, a symbolic link source raises NotImplementedError.
    """
    _check_path(src)
    _check_path(dst)
    if _samefile(src, dst):
        raise SameFileError("".join((repr(src), " and ", repr(dst), " are the same file")))
    _check_fifo(src)
    _check_fifo(dst)
    if not follow_symlinks and os.path.islink(src):
        raise NotImplementedError("shutil cannot recreate symbolic links")

    with io.FileIO(src, "rb") as fsrc:
        try:
            # Own the raw destination even if BufferedWriter construction fails.
            with io.FileIO(dst, "wb") as raw:
                with io.BufferedWriter(raw) as fdst:
                    copyfileobj(fsrc, fdst)
        except IsADirectoryError:
            if not os.path.exists(dst):
                raise FileNotFoundError("".join(("Directory does not exist: ", str(dst))))
            raise
    return dst


def copy(src, dst, *, follow_symlinks=True):
    """Copy file contents and mode bits, resolving a directory destination."""
    # Validate before basename/join and before isdir can inspect the C prefix.
    _check_path(src)
    _check_path(dst)
    if os.path.isdir(dst):
        dst = os.path.join(dst, os.path.basename(src))
    copyfile(src, dst, follow_symlinks=follow_symlinks)
    os.chmod(dst, stat.S_IMODE(os.stat(src)[stat.ST_MODE]))
    return dst


def _mode_islink(path):
    try:
        _check_path(path)
    except ValueError:
        # A failed link probe leaves the error to the subsequent stat or chmod.
        return False
    return os.path.islink(path)


def copymode(src, dst, *, follow_symlinks=True):
    """Copy mode bits between POSIX string paths and return None.

    With follow_symlinks=False, copy the mode of the link itself when both
    paths are symlinks. This case does nothing where link modes are unsupported.
    """
    if not follow_symlinks and _mode_islink(src) and _mode_islink(dst):
        if _os._has_lchmod:
            chmod_path = _os._lchmod
            mode = os.lstat(src)[stat.ST_MODE]
            chmod_path(dst, stat.S_IMODE(mode))
        return

    chmod_path = os.chmod
    _check_path(src)
    mode = os.stat(src)[stat.ST_MODE]
    mode = stat.S_IMODE(mode)
    _check_path(dst)
    chmod_path(dst, mode)


def which(cmd, mode=os.F_OK | os.X_OK, path=None):
    """Return the first accessible non-directory path for a POSIX command.

    With no path override, search PATH, or os.defpath if PATH is unset.
    A command with a directory component is checked directly.
    """
    if not isinstance(cmd, str):
        raise TypeError("shutil.which requires a string command")

    parts = os.path.split(cmd)
    directory = parts[0]
    name = parts[1]
    if directory:
        directories = (directory,)
    else:
        if path is None:
            path = os.getenv("PATH")
            if path is None:
                path = os.defpath
        if not isinstance(path, str):
            raise TypeError("shutil.which requires a string search path")
        if not path:
            return None
        directories = path.split(os.pathsep)

    seen = {}
    for directory in directories:
        if directory in seen:
            continue
        seen[directory] = None
        candidate = os.path.join(directory, name)
        # Native POSIX calls would inspect the prefix before an embedded NUL.
        if str.find(candidate, "\x00") != -1:
            continue
        # access() uses real IDs and can succeed even if stat() fails.
        try:
            os.stat(candidate)
        except OSError:
            continue
        except ValueError:
            continue
        if os.access(candidate, mode) and not os.path.isdir(candidate):
            return candidate
    return None
