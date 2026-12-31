"""Compare POSIX copy fixtures with CPython 3.14.10 and inject raw I/O faults.

Run with python3.14 tests/host/test_shutil_copyfile.py [path/to/clovervm].
"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile


ALIASES = """\
import io
import os
import shutil
import stat


def raises(expected, fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except expected as error:
        return error
    assert False


def read(path):
    with io.FileIO(path, "rb") as stream:
        return stream.readall()


for alias in ("./src", "hard", "link"):
    for follow in (True, False):
        raises(shutil.SameFileError, shutil.copyfile, "src", alias,
               follow_symlinks=follow)
raises(shutil.SameFileError, shutil.copyfile, "link", "hard", follow_symlinks=False)
assert read("src") == b"contents"
for endpoint in ("fifo", "fifo-link"):
    raises(shutil.SpecialFileError, shutil.copyfile, endpoint, "absent",
           follow_symlinks=False)
    raises(shutil.SpecialFileError, shutil.copyfile, "src", endpoint)
raises(shutil.SameFileError, shutil.copyfile, "fifo", "fifo-link")
assert not os.path.lexists("absent")


class DiagnosticText(str):
    def __add__(self, suffix):
        raise AssertionError("diagnostic invoked __add__")

    def __radd__(self, prefix):
        raise AssertionError("diagnostic invoked __radd__")


class ReportedPath(DiagnosticText):
    def __str__(self):
        return DiagnosticText("reported path")

    def __repr__(self):
        return DiagnosticText("path repr")


error = raises(shutil.SpecialFileError, shutil.copyfile, ReportedPath("fifo"), "absent")
assert str(error) == "`reported path` is a named pipe"
assert not os.path.lexists("absent")
label = ReportedPath("src")
error = raises(shutil.SameFileError, shutil.copyfile, label, "src")
assert str(error) == "path repr and 'src' are the same file"
error = raises(shutil.SameFileError, shutil.copyfile, "src", label)
assert str(error) == "'src' and path repr are the same file"
assert read("src") == b"contents"

# Inject the destination-open error so this branch is tested on every POSIX host.
uses_builtin_open = hasattr(shutil, "_HAS_FCOPYFILE")
if uses_builtin_open:
    original_open = open
else:
    original_open = io.open


def fail_directory_open(path, mode, **options):
    if mode == "wb":
        raise IsADirectoryError("injected destination open failure")
    return original_open(path, mode, **options)


if uses_builtin_open:
    shutil.open = fail_directory_open
else:
    io.open = fail_directory_open
try:
    error = raises(FileNotFoundError, shutil.copyfile, "src", ReportedPath("absent"))
    assert str(error) == "Directory does not exist: reported path"
finally:
    if uses_builtin_open:
        del shutil.open
    else:
        io.open = original_open


class SourcePath(str):
    def startswith(self, prefix):
        raise AssertionError("join received the source subclass")


class InvalidComponent:
    def startswith(self, prefix):
        return False

    def __radd__(self, prefix):
        return "sibling"


class InvalidBasename(str):
    def __getitem__(self, key):
        return InvalidComponent()


class ReflectedComponent(str):
    def __radd__(self, prefix):
        if prefix == "/":
            return "/safe"
        return "sibling"


class ReflectedBasename(str):
    def __getitem__(self, key):
        return ReflectedComponent("component")


class DirectoryPath(str):
    def __eq__(self, other):
        raise AssertionError("join used equality instead of truth testing")

    def __iadd__(self, suffix):
        assert suffix == "/part"
        return "in-place result"


assert os.path.join(DirectoryPath("dir"), "part") == "in-place result"
raises(TypeError, shutil.copy, InvalidBasename("src"), "dir")
assert read("sibling") == b"sentinel"
assert shutil.copy(ReflectedBasename("src"), "dir") == "dir/safe"
assert read("dir/safe") == b"contents"
assert read("sibling") == b"sentinel"

assert shutil.copyfile("link", "through-link") == "through-link"
assert not os.path.islink("through-link") and read("through-link") == b"contents"
assert shutil.copyfile("src", "dangling-dst", follow_symlinks=False) == "dangling-dst"
assert os.path.islink("dangling-dst") and read("target") == b"contents"
assert shutil.copy("src", "dir-link") == "dir-link/src"
assert stat.S_IMODE(os.stat("dir/src")[stat.ST_MODE]) == 489  # 0o751
os.unlink("dir/src")
assert shutil.copy(SourcePath("src"), "dir") == "dir/src"
assert read("dir/src") == b"contents"
raises(FileNotFoundError, shutil.copyfile, "dangling-src", "absent")

for paths in (("link", "new-link"), ("dangling-src", "new-dangling")):
    source = paths[0]
    dest = paths[1]
    try:
        assert shutil.copyfile(source, dest, follow_symlinks=False) == dest
    except NotImplementedError:
        assert not os.path.lexists(dest)
        print("no-follow unavailable")
    else:
        assert os.path.islink(dest)
        print("link recreated")


class PathLike:
    def __fspath__(self):
        return "pathlike-dst"


for dest in (b"bytes-dst", PathLike()):
    try:
        assert shutil.copyfile("src", dest) is dest
    except TypeError:
        print("string paths only")
    else:
        assert read(dest) == b"contents"
        print("converted path")
"""


RAW_FAILURES = """\
import _textio
import shutil


def read(path):
    with original_file(path, "rb") as stream:
        return stream.readall()


failure = OSError("injected")
original_file = _textio.FileIO
original_writer = _textio.BufferedWriter
opened = []
write_counts = []
fail_at = ""


class ShortWriter(original_file):
    def write(self, data):
        write_counts.append(len(data))
        if fail_at == "flush" and len(write_counts) == 2:
            raise failure
        return original_file.write(self, data[:2])


def tracked_file(path, mode, closefd):
    if mode == "w" and fail_at == "open":
        raise failure
    if mode == "w":
        stream = ShortWriter(path, mode, closefd)
    else:
        stream = original_file(path, mode, closefd)
    opened.append(stream)
    return stream


def fail_writer(raw, size):
    assert raw is opened[1]
    raise failure


_textio.FileIO = tracked_file
try:
    assert shutil.copyfile("src", "short-writes") == "short-writes"
    assert write_counts == [8, 6, 4, 2]
    assert read("short-writes") == b"contents"
    assert len(opened) == 2 and opened[0].closed and opened[1].closed

    for fail_at in ("open", "wrapper", "flush"):
        opened.clear()
        write_counts.clear()
        if fail_at == "wrapper":
            _textio.BufferedWriter = fail_writer
        else:
            _textio.BufferedWriter = original_writer
        try:
            shutil.copyfile("src", fail_at)
        except OSError as error:
            assert error is failure
        else:
            assert False
        if fail_at == "open":
            assert len(opened) == 1
        else:
            assert len(opened) == 2 and opened[1].closed
        assert opened[0].closed
    assert write_counts == [8, 6]
    assert read("wrapper") == b""
    assert read("flush") == b"co"
finally:
    _textio.BufferedWriter = original_writer
    _textio.FileIO = original_file
"""


MODE_LINKS = """\
import os
import shutil
import stat


def mode(path):
    return stat.S_IMODE(os.lstat(path)[stat.ST_MODE])


def missing(src, dst, filename, follow_symlinks):
    try:
        shutil.copymode(src, dst, follow_symlinks=follow_symlinks)
    except FileNotFoundError as error:
        assert error.filename == filename
    else:
        assert False


def no_link_change():
    before = mode("mode-link"), mode("dangling-dst"), mode("mode-dst")
    assert shutil.copymode("link", "mode-link", follow_symlinks=False) is None
    assert shutil.copymode("dangling-src", "dangling-dst", follow_symlinks=False) is None
    assert (mode("mode-link"), mode("dangling-dst"), mode("mode-dst")) == before


source_mode = mode("src")
old_mode = mode("mode-dst")
link_mode = mode("mode-link")
assert shutil.copymode("src", "hard") is None
assert shutil.copymode("link", "mode-link") is None
assert mode("mode-dst") == source_mode and mode("mode-link") == link_mode
for paths in (("link", "mode-dst"), ("src", "mode-link")):
    os.chmod("mode-dst", old_mode)
    assert shutil.copymode(paths[0], paths[1], follow_symlinks=False) is None
    assert mode("mode-dst") == source_mode and mode("mode-link") == link_mode

missing("dangling-src", "mode-dst", "dangling-src", False)
missing("src", "dangling-dst", "dangling-dst", False)
missing("dangling-src", "dangling-dst", "dangling-src", True)
os.chmod("mode-dst", old_mode)

if hasattr(shutil, "_os"):
    native = shutil._os
    lchmod = native._lchmod
    supports_link_modes = native._has_lchmod
else:
    native = None
    supports_link_modes = hasattr(os, "lchmod")

if supports_link_modes:
    assert shutil.copymode("link", "mode-link", follow_symlinks=False) is None
    assert mode("mode-link") == mode("link") and mode("mode-dst") == old_mode
    assert shutil.copymode("dangling-src", "dangling-dst", follow_symlinks=False) is None
    assert mode("dangling-dst") == mode("dangling-src")

    if native is None:
        lchmod = os.lchmod
        os.lchmod("mode-link", link_mode)
        del os.lchmod
        try:
            no_link_change()
        finally:
            os.lchmod = lchmod
    else:
        try:
            lchmod("mode-link\\x00tail", link_mode)
        except ValueError:
            assert mode("mode-link") == mode("link")
        else:
            assert False
        assert lchmod("mode-link", link_mode) is None
        native._has_lchmod = 0
        try:
            no_link_change()
        finally:
            native._has_lchmod = supports_link_modes
else:
    no_link_change()
    if native is not None:
        assert lchmod("mode-link", source_mode) is None
        assert mode("mode-link") == link_mode and mode("mode-dst") == old_mode

failure = PermissionError("chmod failed")


def fail_chmod(path, bits):
    assert path == "mode-dst" and bits == source_mode
    raise failure


original_chmod = os.chmod
os.chmod = fail_chmod
try:
    shutil.copymode("src", "mode-dst")
except PermissionError as error:
    assert error is failure
else:
    assert False
finally:
    os.chmod = original_chmod


def check_stat_callback():
    original_stat = os.stat

    def replace_chmod(path):
        os.chmod = fail_chmod
        return original_stat(path)

    os.stat = replace_chmod
    try:
        assert shutil.copymode("src", "mode-dst") is None
    finally:
        os.stat = original_stat
        os.chmod = original_chmod
    assert mode("mode-dst") == source_mode


check_stat_callback()
"""


def compare(executable, vm, shared_test):
    with tempfile.TemporaryDirectory(prefix="clover-shutil-oracle-") as tmp:
        root = Path(tmp)
        source = root / "src"
        source.write_bytes(b"contents")
        source.chmod(0o751)
        (root / "sibling").write_bytes(b"sentinel")
        os.link(source, root / "hard")
        os.symlink("src", root / "link")
        os.symlink("missing", root / "dangling-src")
        os.symlink("target", root / "dangling-dst")
        (root / "mode-dst").touch(mode=0o600)
        os.symlink("mode-dst", root / "mode-link")
        if hasattr(os, "lchmod"):
            os.lchmod(root / "link", 0o741)
            os.lchmod(root / "mode-link", 0o601)
            os.lchmod(root / "dangling-src", 0o731)
            os.lchmod(root / "dangling-dst", 0o601)
        os.mkfifo(root / "fifo", 0o600)
        os.symlink("fifo", root / "fifo-link")
        (root / "dir").mkdir()
        os.symlink("dir", root / "dir-link")
        subprocess.run([executable, shared_test], cwd=root, check=True, timeout=30)
        subprocess.run([executable, shared_test.with_name("test_shutil_copymode.py")],
                       cwd=root, check=True, timeout=10)

        script = root / "mode_links.py"
        script.write_text(MODE_LINKS)
        subprocess.run([executable, script], cwd=root, check=True, timeout=10)

        script = root / "aliases.py"
        script.write_text(ALIASES)
        result = subprocess.run([executable, script], cwd=root, check=True, timeout=10,
                                stdout=subprocess.PIPE, text=True)
        if vm:
            assert result.stdout.splitlines() == ["no-follow unavailable"] * 2 + ["string paths only"] * 2
            script = root / "raw_failures.py"
            script.write_text(RAW_FAILURES)
            subprocess.run([executable, script], cwd=root, check=True, timeout=10)
        else:
            assert result.stdout.splitlines() == ["link recreated"] * 2 + ["converted path"] * 2
            assert os.readlink(root / "new-link") == "src"
            assert os.readlink(root / "new-dangling") == "missing"


if __name__ == "__main__":
    assert sys.implementation.name == "cpython" and sys.version_info[:3] == (3, 14, 10)
    repo = Path(__file__).resolve().parents[2]
    binary = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else repo / "build-debug/src/clovervm"
    shared = repo / "tests/python/test_shutil_copyfile.py"
    compare(sys.executable, False, shared)
    compare(binary, True, shared)
    print("CPython and CloverVM shutil fixtures passed")
