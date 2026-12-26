"""Checks for the POSIX fixture prepared by check_clovervm_cli.cmake."""

import errno
import os
from pathlib import Path, PurePosixPath


def expect_error(expected, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except expected as error:
        return error
    raise AssertionError("expected an exception")


def expect_resolve_error(path, expected_errno, filename):
    error = expect_error(OSError, path.resolve, strict=True)
    assert error.errno == expected_errno
    assert error.filename == str(filename)


script = Path(__file__).resolve(strict=True)
root = script.parents[1]
logics = root / "LOGICS.md"
assert root.name == "pathlib-project"
assert isinstance(root, Path) and isinstance(logics, Path)
assert str(Path(PurePosixPath(str(root)), "LOGICS.md")) == str(logics)
assert str(Path().resolve()) == os.getcwd()
expect_error(TypeError, Path, b"LOGICS.md")

relative = root / "relative"
absolute = root / "absolute"
dangling = root / "dangling"
cycle = root / "cycle"
assert str(relative.resolve(strict=True)) == str(root / "nested" / "dir")
assert str((relative / "..").resolve()) == str(root / "nested")
assert str((relative / ".." / "new").resolve()) == str(root / "nested" / "new")
assert str((relative / ".." / ".." / "relative").resolve(strict=True)) == str(relative.resolve())
assert str(absolute.resolve(True)) == str(logics)
assert str((root / "long").resolve(True)) == str(logics)
assert str((dangling / "child").resolve()) == str(root / "missing" / "child")
assert str((dangling / ".." / "absolute").resolve()) == str(logics)
assert str((cycle / "child").resolve()) == str(cycle / "child")
assert str((logics / "..").resolve()) == str(root)
expect_resolve_error(dangling / "child", errno.ENOENT, root / "missing")
expect_resolve_error(relative / "new", errno.ENOENT, root / "nested" / "dir" / "new")
expect_resolve_error(logics / "..", errno.ENOTDIR, logics)
expect_resolve_error(root / "trailing", errno.ENOTDIR, logics)
expect_resolve_error(cycle, errno.ELOOP, cycle)

nul = root / "LOGICS.md\x00suffix"
expect_error(ValueError, nul.resolve)
expect_error(ValueError, nul.resolve, strict=True)
missing_prefix = root / "missing" / "child\x00suffix"
file_prefix = logics / "child\x00suffix"
expect_resolve_error(missing_prefix, errno.ENOENT, root / "missing")
expect_resolve_error(file_prefix, errno.ENOTDIR, logics)
expect_error(ValueError, missing_prefix.resolve)
expect_error(ValueError, file_prefix.resolve)
assert logics.is_file() and logics.is_file(follow_symlinks=False)
assert absolute.is_file() and not absolute.is_file(follow_symlinks=False)
for path in (root, relative, dangling, cycle, logics / "child", nul):
    assert not path.is_file() and not path.is_file(follow_symlinks=False)
expect_error(TypeError, logics.is_file, False)

# The directory listing temporarily opens one descriptor both times.
fd_dir = "/dev/fd"
has_fd_dir = os.path.isdir(fd_dir)
if has_fd_dir:
    before = sorted(os.listdir(fd_dir))
assert logics.read_text() == "caf\u00e9\nnext\nlast\n"
assert absolute.read_text(encoding="utf-8") == "caf\u00e9\nnext\nlast\n"
assert logics.read_text("utf-8", "strict", "") == "caf\u00e9\r\nnext\rlast\n"
expect_error(LookupError, logics.read_text, encoding="no-such-codec")
expect_error(ValueError, logics.read_text, newline="invalid")
expect_error(UnicodeDecodeError, (root / "invalid.txt").read_text)
expect_error(FileNotFoundError, dangling.read_text)
expect_error(FileNotFoundError, dangling.read_text, encoding="no-such-codec")
expect_error(FileNotFoundError, dangling.read_text, newline="invalid")
for option in ("encoding", "errors", "newline"):
    expect_error(TypeError, dangling.read_text, **{option: 1})
    expect_error(ValueError, dangling.read_text, **{option: "\x00"})
expect_error(IsADirectoryError, root.read_text)
expect_error(ValueError, nul.read_text)
if has_fd_dir:
    assert sorted(os.listdir(fd_dir)) == before
