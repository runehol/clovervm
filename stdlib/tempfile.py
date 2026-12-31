"""Temporary file and directory creation on POSIX."""

import errno as _errno
import os as _os
from _io import FileIO as _FileIO
from _tempfile import _close_fd, _create_file, _probe_file


__all__ = ("gettempdir", "mkstemp", "mkdtemp", "NamedTemporaryFile")

tempdir = None
_ATTEMPTS = 20
_NAME_LENGTH = 8
_NAME_ALPHABET = "abcdefghijklmnopqrstuvwxyz012345"
_DIRECTORY_MODE = 448  # 0o700


def _random_name():
    with _FileIO("/dev/urandom", "rb") as source:
        data = b""
        while len(data) < _NAME_LENGTH:
            chunk = source.read(_NAME_LENGTH - len(data))
            if not chunk:
                raise OSError(_errno.EIO, "Could not read temporary name entropy")
            data += chunk
    # Five uniform bits per character keep names the same length as CPython's.
    name = ""
    for byte in data:
        name += _NAME_ALPHABET[byte & 31]
    return name


def _candidate_tempdirs():
    candidates = []
    for variable in ("TMPDIR", "TEMP", "TMP"):
        directory = _os.getenv(variable)
        if directory:
            candidates.append(directory)
    candidates.extend(("/tmp", "/var/tmp", "/usr/tmp"))
    try:
        candidates.append(_os.getcwd())
    except OSError:
        candidates.append(_os.curdir)
    return candidates


def _default_tempdir():
    candidates = _candidate_tempdirs()
    for directory in candidates:
        if directory != _os.curdir:
            directory = _os.path.abspath(directory)
        for attempt in range(_ATTEMPTS):
            path = _os.path.join(directory, _random_name())
            try:
                _probe_file(path)
                return directory
            except FileExistsError:
                continue
            except OSError:
                break
    raise FileNotFoundError(_errno.ENOENT, "No usable temporary directory found")


def gettempdir():
    """Return the cached temporary directory, discovering it if needed."""
    global tempdir
    if tempdir is None:
        tempdir = _default_tempdir()
    if not isinstance(tempdir, str):
        raise TypeError("tempdir must be a string or None")
    return tempdir


def _parameters(suffix, prefix, directory):
    for value in (suffix, prefix, directory):
        if value is not None and not isinstance(value, str):
            raise TypeError("temporary path components must be strings or None")
    if suffix is None:
        suffix = ""
    if prefix is None:
        prefix = "tmp"
    if directory is None:
        directory = gettempdir()
    return suffix, prefix, directory


def mkstemp(suffix=None, prefix=None, dir=None, text=False):
    """Return an open read/write descriptor and its absolute filename.

    The caller owns the descriptor and is responsible for removing the file.
    """
    parameters = _parameters(suffix, prefix, dir)
    suffix = parameters[0]
    prefix = parameters[1]
    bool(text)  # POSIX uses the same descriptor flags in either mode.
    directory = _os.path.abspath(parameters[2])
    for attempt in range(_ATTEMPTS):
        path = _os.path.join(directory, prefix + _random_name() + suffix)
        try:
            fd = _create_file(path)
            return fd, path
        except FileExistsError:
            continue
    raise FileExistsError(_errno.EEXIST, "No usable temporary file name found")


class _TemporaryFileWrapper:
    def __init__(self, file, name, delete, delete_on_close):
        self.file = file
        self.name = name
        self._owned_file = file
        self._path = name
        self._delete = delete
        self._delete_on_close = delete_on_close
        self._close_called = False
        self._cleanup_called = False

    @property
    def closed(self):
        return self.file.closed

    @property
    def mode(self):
        return self.file.mode

    def read(self, size=-1, /):
        return self.file.read(size)

    def readall(self):
        return self.file.readall()

    def readinto(self, buffer, /):
        return self.file.readinto(buffer)

    def readline(self, size=-1, /):
        return self.file.readline(size)

    def write(self, data, /):
        return self.file.write(data)

    def seek(self, offset, whence=0, /):
        return self.file.seek(offset, whence)

    def tell(self):
        return self.file.tell()

    def flush(self):
        return self.file.flush()

    def fileno(self):
        return self.file.fileno()

    def isatty(self):
        return self.file.isatty()

    def readable(self):
        return self.file.readable()

    def writable(self):
        return self.file.writable()

    def seekable(self):
        return self.file.seekable()

    def __iter__(self):
        return iter(self.file)

    def __enter__(self):
        self.file.__enter__()
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        result = self.file.__exit__(exc_type, exc_value, traceback)
        self._cleanup()
        return result

    def _cleanup(self):
        if self._cleanup_called:
            return
        # A later attempt could unlink a different file at the same path.
        self._cleanup_called = True
        try:
            if not self._close_called:
                self._close_called = True
                self._owned_file.close()
        finally:
            if self._delete:
                try:
                    _os.unlink(self._path)
                except FileNotFoundError:
                    pass

    def close(self):
        if self._close_called:
            return
        self._close_called = True
        try:
            self._owned_file.close()
        finally:
            if self._delete and self._delete_on_close:
                self._cleanup()


def NamedTemporaryFile(mode="w+b", buffering=-1, encoding=None, newline=None,
                       suffix=None, prefix=None, dir=None, delete=True, *,
                       errors=None, delete_on_close=True):
    """Create a named POSIX binary file with explicit cleanup.

    Pass buffering=0. Use a context manager or close the wrapper explicitly.
    With delete_on_close=False, only context exit removes the file when
    delete=True. Abandoning an open wrapper leaves the descriptor and path.
    """
    if not isinstance(mode, str):
        raise TypeError("mode must be a string")
    mode = str.__str__(mode)
    for option in mode:
        if option not in "rwax+b":
            raise ValueError("invalid binary mode")
    access_modes = (
        mode.count("r") + mode.count("w") + mode.count("x") + mode.count("a")
    )
    if access_modes != 1 or mode.count("b") != 1 or mode.count("+") > 1:
        raise ValueError("invalid binary mode")
    if not isinstance(buffering, int):
        raise TypeError("buffering must be an integer")
    if int.__int__(buffering) != 0:
        raise ValueError("NamedTemporaryFile requires buffering=0")
    for option in (encoding, newline, errors):
        if option is not None:
            if not isinstance(option, str):
                raise TypeError("encoding, newline, and errors must be strings or None")
            raise ValueError("binary mode doesn't take encoding, newline, or errors")

    file = None
    created = mkstemp(suffix, prefix, dir)
    fd = created[0]
    name = created[1]
    try:
        # FileIO takes ownership only if construction succeeds.
        file = _FileIO(fd, mode)
        file.name = name
        return _TemporaryFileWrapper(file, name, delete, delete_on_close)
    except BaseException:
        try:
            if file is None:
                _close_fd(fd)
            else:
                file.close()
        finally:
            _os.unlink(name)
        raise


def mkdtemp(suffix=None, prefix=None, dir=None):
    """Return the absolute path of a private directory the caller must remove."""
    parameters = _parameters(suffix, prefix, dir)
    suffix = parameters[0]
    prefix = parameters[1]
    directory = parameters[2]
    for attempt in range(_ATTEMPTS):
        path = _os.path.join(directory, prefix + _random_name() + suffix)
        if "\0" in path:
            raise ValueError("embedded null character")
        absolute_path = _os.path.abspath(path)
        try:
            _os.mkdir(path, _DIRECTORY_MODE)
            return absolute_path
        except FileExistsError:
            continue
    raise FileExistsError(_errno.EEXIST, "No usable temporary directory name found")
