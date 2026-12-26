"""Low-level temporary file and directory creation on POSIX."""

import errno as _errno
import os as _os
from _io import FileIO as _FileIO
from _tempfile import _create_file, _probe_file


__all__ = ("gettempdir", "mkstemp", "mkdtemp")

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
