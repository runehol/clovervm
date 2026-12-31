"""Checks for the POSIX fixture prepared by check_clovervm_cli.cmake."""

import errno
import io
import os
import stat
import _textio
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


class BytesPayload(bytes):
    def __bytes__(self):
        raise AssertionError("used the conversion hook")

    def __len__(self):
        raise AssertionError("used the length hook")

    def __getitem__(self, key):
        raise AssertionError("used the item hook")


class TextPayload(str):
    def __len__(self):
        raise AssertionError("used the length hook")

    def replace(self, old, new):
        raise AssertionError("used the replacement hook")

    def encode(self, encoding):
        raise AssertionError("used the encoding hook")


class ConversionOnly:
    def __bytes__(self):
        raise AssertionError("used the conversion hook")


class Redirect(Path):
    def __str__(self):
        self.mutable[0] = 65
        return self.destination


class InjectedFailure(Exception):
    pass


class TestRaw:
    def __init__(self, path, mode, closefd):
        self.file = TestRaw.file_io(path, mode, closefd)
        TestRaw.streams.append(self.file)

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        self.close()

    @property
    def closed(self):
        return self.file.closed

    def writable(self):
        if TestRaw.failure == "construct":
            raise InjectedFailure(TestRaw.failure)
        return self.file.writable()

    def readall(self):
        raise InjectedFailure(TestRaw.failure)

    def write(self, data):
        if TestRaw.failure in ("transfer", "flush"):
            raise InjectedFailure(TestRaw.failure)
        return self.file.write(data[:2])

    def close(self):
        self.file.close()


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


def check_stat_helpers():
    target = str(logics)
    link = str(absolute)
    target_stat = os.stat(target)
    assert os.path.getsize(target) == len("café\r\nnext\rlast\n".encode("utf-8"))
    for entry in (
        (os.path.getsize, stat.ST_SIZE, int),
        (os.path.getatime, stat.ST_ATIME, float),
        (os.path.getmtime, stat.ST_MTIME, float),
        (os.path.getctime, stat.ST_CTIME, float),
    ):
        helper = entry[0]
        field = entry[1]
        result_type = entry[2]
        result = helper(target)
        assert result.__class__ is result_type
        assert result == target_stat[field]
        assert helper(link) == result
        expect_error(TypeError, helper, filename=target)
        expect_error(TypeError, helper)
        expect_error(TypeError, helper, target, target)
        expect_error(TypeError, helper, None)
        expect_error(ValueError, helper, target + "\x00suffix")
        for failure in (
            (str(root / "missing"), FileNotFoundError, errno.ENOENT),
            (str(dangling), FileNotFoundError, errno.ENOENT),
            (str(logics / "child"), NotADirectoryError, errno.ENOTDIR),
            (str(cycle), OSError, errno.ELOOP),
        ):
            path = failure[0]
            error = expect_error(failure[1], helper, path)
            assert error.errno == failure[2]
            assert error.filename == path


check_stat_helpers()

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


class UnrenderablePath(Path):
    def __str__(self):
        raise self.error("cannot render path")


class InvalidFollowOption:
    def __bool__(self):
        raise ValueError("cannot test truth")


def check_path_predicates():
    for case in (
        (root, (True, True, True, True)),
        (logics, (True, True, False, False)),
        (relative, (True, True, True, False)),
        (absolute, (True, True, False, False)),
        (dangling, (False, True, False, False)),
        (cycle, (False, True, False, False)),
        (relative / ".." / "dir", (True, True, True, True)),
        (root / "missing", (False, False, False, False)),
        (logics / "child", (False, False, False, False)),
        (nul, (False, False, False, False)),
    ):
        path = case[0]
        expected = case[1]
        assert path.exists() is expected[0]
        assert path.exists(follow_symlinks=False) is expected[1]
        assert path.is_dir() is expected[2]
        assert path.is_dir(follow_symlinks=False) is expected[3]

    for check in (root.exists, root.is_dir):
        expect_error(TypeError, check, False)
        expect_error(TypeError, check, follow=False)
        expect_error(ValueError, check, follow_symlinks=InvalidFollowOption())

    path = UnrenderablePath("unrenderable")
    for error in (OSError, ValueError, TypeError):
        path.error = error
        expect_error(error, path.iterdir)
        for check in (path.exists, path.is_dir):
            for follow in (True, False):
                if error is TypeError:
                    expect_error(TypeError, check, follow_symlinks=follow)
                else:
                    assert check(follow_symlinks=follow) is False


class ListingPath(Path):
    constructed_from = []
    fail = False

    def __init__(self, path):
        Path.__init__(self, path)
        ListingPath.constructed_from.append(path)
        if ListingPath.fail:
            raise StopIteration


def check_path_identity():
    hardlink = root / "hardlink"
    missing = root / "missing"
    for path in (relative, absolute, dangling, cycle):
        assert path.is_symlink() is True
    for path in (root, logics, hardlink, missing, logics / "child", nul):
        assert path.is_symlink() is False
    expect_error(TypeError, logics.is_symlink, False)
    expect_error(TypeError, logics.is_symlink, follow_symlinks=False)

    assert logics.samefile(hardlink) is True
    assert logics.samefile(other_path=PurePosixPath(str(hardlink))) is True
    assert logics.samefile(str(hardlink) + "/") is True
    assert absolute.samefile(logics) is True
    assert relative.samefile(root / "nested" / "dir") is True
    assert logics.samefile(root / "invalid.txt") is False

    expect_error(TypeError, logics.samefile)
    expect_error(TypeError, logics.samefile, hardlink, absolute)
    expect_error(TypeError, logics.samefile, 42)
    expect_error(ValueError, logics.samefile, nul)
    for case in (
        (logics, str(missing), missing),
        (logics, dangling, dangling),
        (dangling, logics, dangling),
        (missing, 42, missing),
        (missing, nul, missing),
    ):
        error = expect_error(FileNotFoundError, case[0].samefile, case[1])
        assert error.errno == errno.ENOENT and error.filename == str(case[2])

    unrenderable = UnrenderablePath("unrenderable")
    unrenderable.error = AssertionError
    expect_error(AssertionError, logics.samefile, unrenderable)
    error = expect_error(FileNotFoundError, missing.samefile, unrenderable)
    assert error.filename == str(missing)


def check_iterdir():
    def listed(path):
        names = []
        for child in path.iterdir():
            names.append(str(child))
        return sorted(names)

    for case in (
        (root / "missing", FileNotFoundError, errno.ENOENT),
        (dangling, FileNotFoundError, errno.ENOENT),
        (logics, NotADirectoryError, errno.ENOTDIR),
        (logics / "child", NotADirectoryError, errno.ENOTDIR),
        (cycle, OSError, errno.ELOOP),
    ):
        path = case[0]
        error = expect_error(case[1], path.iterdir)
        assert error.errno == case[2] and error.filename == str(path)
    expect_error(ValueError, nul.iterdir)
    expect_error(TypeError, root.iterdir, False)
    expect_error(TypeError, root.iterdir, path=".")

    directory = root / "nested" / "dir"
    assert list(directory.iterdir()) == []
    try:
        (directory / "first").write_bytes(b"")
        (directory / "second").write_bytes(b"")
        assert listed(relative) == [
            str(relative / "first"), str(relative / "second"),
        ]
        cwd = os.getcwd()
        os.chdir(str(directory))
        try:
            assert listed(Path("./")) == ["first", "second"]
            assert listed(Path("../dir")) == ["../dir/first", "../dir/second"]
        finally:
            os.chdir(cwd)

        double_root = "/" + str(directory)
        assert listed(Path(double_root)) == [
            double_root + "/first", double_root + "/second",
        ]

        path = ListingPath(str(directory) + "//./")
        ListingPath.constructed_from.clear()
        children = path.iterdir()
        assert iter(children) is children
        assert ListingPath.constructed_from == []
        os.rename(str(directory / "first"), str(directory / "renamed"))
        child = next(children)
        assert child.__class__ is ListingPath
        assert ListingPath.constructed_from == [str(child)]
        names = [child.name]
        for child in children:
            names.append(child.name)
        assert sorted(names) == ["first", "second"]
        expect_error(StopIteration, next, children)

        children = path.iterdir()
        ListingPath.fail = True
        try:
            expect_error(RuntimeError, next, children)
        finally:
            ListingPath.fail = False
        expect_error(StopIteration, next, children)
    finally:
        for name in ("first", "second", "renamed"):
            try:
                os.unlink(str(directory / name))
            except FileNotFoundError:
                pass


check_path_predicates()
check_path_identity()
check_iterdir()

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


def check_binary_paths(binary, payload):
    assert absolute.read_bytes() == b"caf\xc3\xa9\r\nnext\rlast\n"
    assert (root / "invalid.txt").read_bytes() == b"\xff"
    expect_error(TypeError, logics.read_bytes, 0)

    assert binary.write_bytes(data=payload) == len(payload)
    assert binary.read_bytes() == payload
    assert binary.write_bytes(bytearray(b"shorter")) == 7
    assert binary.read_bytes() == b"shorter"
    assert binary.write_bytes(b"") == 0
    assert binary.read_bytes() == b""

    assert binary.write_bytes(BytesPayload(b"stored")) == 6
    absent = root / "absent.dat"
    for invalid in ("text", [65], 8, ConversionOnly()):
        expect_error(TypeError, binary.write_bytes, invalid)
        expect_error(TypeError, absent.write_bytes, invalid)
        expect_error(TypeError, nul.write_bytes, invalid)
        assert binary.read_bytes() == b"stored"
    assert not absent.is_file()

    error = expect_error(FileNotFoundError, absent.read_bytes)
    assert error.errno == errno.ENOENT and error.filename == str(absent)
    child = absent / "child"
    error = expect_error(FileNotFoundError, child.write_bytes, b"x")
    assert error.errno == errno.ENOENT and error.filename == str(child)
    assert expect_error(IsADirectoryError, root.read_bytes).errno == errno.EISDIR
    assert expect_error(IsADirectoryError, root.write_bytes, b"x").errno == errno.EISDIR
    expect_error(ValueError, nul.read_bytes)
    expect_error(ValueError, nul.write_bytes, b"x")

    # Writing through a dangling symlink creates its target.
    assert dangling.write_bytes(b"linked") == 6
    assert (root / "missing").read_bytes() == b"linked"
    assert dangling.is_file() and not dangling.is_file(follow_symlinks=False)

    mutable = bytearray(b"before")
    redirect = Redirect(str(absent))
    redirect.mutable = mutable
    redirect.destination = str(binary)
    expect_error(TypeError, redirect.write_bytes, "text")
    assert mutable == bytearray(b"before")
    assert redirect.write_bytes(mutable) == 6
    assert mutable == bytearray(b"Aefore")
    assert redirect.read_bytes() == b"before"
    assert not absent.is_file()


def check_binary_cleanup(binary, payload):
    # Exercise ownership with real descriptors and injected raw failures.
    original_file_io = _textio.FileIO
    TestRaw.file_io = original_file_io
    TestRaw.streams = []
    _textio.FileIO = TestRaw
    try:
        TestRaw.failure = ""
        assert binary.write_bytes(b"short writes") == 12
        assert TestRaw.streams[-1].closed
        with original_file_io(str(binary), "rb") as raw:
            assert raw.readall() == b"short writes"

        for case in (
            ("read", binary.read_bytes, ()),
            ("construct", binary.write_bytes, (b"x",)),
            ("transfer", binary.write_bytes, (payload,)),
            ("flush", binary.write_bytes, (b"queued",)),
        ):
            TestRaw.failure = case[0]
            count = len(TestRaw.streams)
            error = expect_error(InjectedFailure, case[1], *case[2])
            assert str(error) == case[0]
            assert len(TestRaw.streams) == count + 1 and TestRaw.streams[-1].closed
    finally:
        _textio.FileIO = original_file_io


binary = root / "binary.dat"
payload = b"\x00\xff\r\n"
while len(payload) <= 2 * io.DEFAULT_BUFFER_SIZE:
    payload += payload
check_binary_paths(binary, payload)
check_binary_cleanup(binary, payload)


def check_text_paths(path):
    text = TextPayload("café\U0001d11e\r\n\n")
    prefix = b"caf\xc3\xa9\xf0\x9d\x84\x9e"
    for case in (
        (None, b"\r\n\n"),
        ("", b"\r\n\n"),
        ("\n", b"\r\n\n"),
        ("\r", b"\r\r\r"),
        ("\r\n", b"\r\r\n\r\n"),
    ):
        assert path.write_text(data=text, encoding="utf-8", errors="strict", newline=case[0]) == 8
        assert path.read_bytes() == prefix + case[1]

    large = "é\n"
    while len(large) <= io.DEFAULT_BUFFER_SIZE:
        large += large
    assert path.write_text(large) == len(large)
    assert path.read_bytes() == large.encode("utf-8")

    assert path.write_text("a", "utf-8", "strict", None) == 1
    assert path.read_bytes() == b"a"
    assert path.write_text("") == 0
    assert path.read_bytes() == b""

    absent = root / "absent-text" / "child"
    fresh = root / "absent-text"
    path.write_bytes(b"original")
    for invalid in (b"text", None, ConversionOnly()):
        expect_error(TypeError, path.write_text, invalid, newline="\x00")
        expect_error(TypeError, fresh.write_text, invalid)
    expect_error(TypeError, path.write_text)
    expect_error(TypeError, path.write_text, "text", data="duplicate")
    expect_error(TypeError, path.write_text, "text", mode="w")
    for option in ("encoding", "errors", "newline"):
        for destination in (path, absent):
            expect_error(TypeError, destination.write_text, "text", **{option: 1})
            expect_error(ValueError, destination.write_text, "text", **{option: "\x00"})
    assert path.read_bytes() == b"original"
    assert not fresh.is_file()

    for case in (
        (LookupError, {"encoding": "unknown-codec"}),
        (LookupError, {"errors": "replace"}),
        (ValueError, {"newline": "invalid"}),
        # Either invalid option can be reported once the file is open.
        (Exception, {"encoding": "unknown-codec", "newline": "invalid"}),
    ):
        expected = case[0]
        options = case[1]
        path.write_bytes(b"original")
        error = expect_error(expected, path.write_text, "text", **options)
        assert isinstance(error, (LookupError, ValueError))
        assert path.read_bytes() == b""
        expect_error(FileNotFoundError, absent.write_text, "text", **options)

    path.write_bytes(b"original")
    expect_error(UnicodeEncodeError, path.write_text, "\ud800")
    assert path.read_bytes() == b""
    expect_error(IsADirectoryError, root.write_text, "text")
    expect_error(ValueError, nul.write_text, "text")


def check_text_cleanup(path):
    original_open = io.open
    original_flush = io.BufferedWriter.flush
    original_close = io.TextIOWrapper.close
    streams = []

    def record_open(file, *args, **options):
        stream = original_open(file, *args, **options)
        streams.append(stream)
        return stream

    def assert_closed(stream):
        assert stream.closed and stream.buffer.closed and stream.buffer.raw.closed

    def fail_flush(writer):
        raise InjectedFailure("flush")

    def fail_close(text):
        original_close(text)
        raise InjectedFailure("close")

    io.open = record_open
    try:
        expect_error(UnicodeEncodeError, path.write_text, "\ud800")
        assert_closed(streams[-1])

        io.BufferedWriter.flush = fail_flush
        error = expect_error(InjectedFailure, path.write_text, "queued")
        assert str(error) == "flush"
        assert_closed(streams[-1])
        io.BufferedWriter.flush = original_flush

        io.TextIOWrapper.close = fail_close
        error = expect_error(InjectedFailure, path.write_text, "queued")
        assert str(error) == "close"
        assert_closed(streams[-1])
    finally:
        io.open = original_open
        io.BufferedWriter.flush = original_flush
        io.TextIOWrapper.close = original_close
    assert path.read_bytes() == b"queued"


text_path = root / "written.txt"
check_text_paths(text_path)
check_text_cleanup(text_path)

if has_fd_dir:
    assert sorted(os.listdir(fd_dir)) == before


mutation_dir_link = root / "mutation-dir-link"
mutation_dangling = root / "mutation-dangling"


def check_mkdir():
    base = root / "created"
    leaf = base / "parent" / "leaf"

    def access_mode(path):
        return os.stat(str(path))[stat.ST_MODE] & 0o777

    old_umask = os.umask(0o027)
    try:
        error = expect_error(FileNotFoundError, leaf.mkdir, exist_ok=True)
        assert error.errno == errno.ENOENT and error.filename == str(leaf)
        assert not base.exists()
        assert leaf.mkdir(0o700, True) is None
        assert access_mode(base) == 0o750
        assert access_mode(leaf.parent) == 0o750
        assert access_mode(leaf) == 0o700
        assert leaf.mkdir(mode=0o777, parents=True, exist_ok=True) is None
        assert access_mode(leaf) == 0o700
        expect_error(FileExistsError, leaf.mkdir, parents=True)
        expect_error(OSError, base.rmdir)
    finally:
        os.umask(old_umask)
        for directory in (leaf, leaf.parent, base):
            try:
                os.rmdir(str(directory))
            except FileNotFoundError:
                pass

    assert mutation_dir_link.mkdir(exist_ok=True) is None
    expect_error(FileExistsError, mutation_dir_link.mkdir)
    for path in (logics, absolute, mutation_dangling):
        expect_error(FileExistsError, path.mkdir, parents=True, exist_ok=True)
    error = expect_error(FileExistsError, (mutation_dangling / "child").mkdir, parents=True)
    assert error.filename == str(mutation_dangling)
    error = expect_error(NotADirectoryError, (logics / "child").mkdir, parents=True, exist_ok=True)
    assert error.errno == errno.ENOTDIR
    expect_error(ValueError, nul.mkdir, parents=True, exist_ok=True)
    expect_error(TypeError, root.mkdir, "bad", exist_ok=True)
    expect_error(TypeError, root.mkdir, parent_mode=0o700)


def check_mkdir_error_precedence():
    mkdir = os.mkdir
    for failure in (PermissionError(errno.EACCES, "injected"),
                    FileNotFoundError(errno.ENOENT, "injected")):
        calls = []

        def fail(path, mode):
            calls.append(path)
            raise failure

        os.mkdir = fail
        try:
            if isinstance(failure, PermissionError):
                assert root.mkdir(exist_ok=True) is None
                assert expect_error(PermissionError, logics.mkdir, exist_ok=True) is failure
                assert calls == [str(root), str(logics)]
            else:
                assert expect_error(FileNotFoundError, Path(".").mkdir,
                                    parents=True, exist_ok=True) is failure
                assert calls == ["."]
        finally:
            os.mkdir = mkdir


def check_path_removal():
    empty = mutation_dir_link / "empty"
    try:
        assert empty.mkdir() is None
        expect_error(OSError, empty.unlink, missing_ok=True)
        assert empty.rmdir() is None
    finally:
        try:
            os.rmdir(str(empty))
        except FileNotFoundError:
            pass
    expect_error(FileNotFoundError, empty.rmdir)
    expect_error(TypeError, empty.rmdir, True)
    expect_error(NotADirectoryError, logics.rmdir)
    expect_error(NotADirectoryError, mutation_dir_link.rmdir)
    expect_error(NotADirectoryError, (logics / "child").unlink, missing_ok=True)
    expect_error(ValueError, nul.unlink, missing_ok=True)

    assert mutation_dangling.unlink() is None
    assert not mutation_dangling.exists(follow_symlinks=False)
    expect_error(FileNotFoundError, mutation_dangling.unlink)
    assert (mutation_dangling / "child").unlink(missing_ok=True) is None
    assert mutation_dir_link.unlink(True) is None
    assert not mutation_dir_link.exists(follow_symlinks=False)
    assert (root / "nested" / "dir").is_dir()


class MovePath(Path):
    reject_result = False

    def __init__(self, path):
        if MovePath.reject_result:
            raise InjectedFailure("result construction")
        Path.__init__(self, path)


def check_path_move(name):
    parent = root / "path-move"
    nested = parent / "nested"
    source = MovePath(str(nested / "source"))
    destination = parent / "destination"
    empty = parent / "empty"
    link = parent / "link"
    cwd = os.getcwd()
    nested.mkdir(parents=True, exist_ok=True)
    try:
        os.chdir(str(parent))
        move = getattr(source, name)
        source.write_bytes(b"new")
        destination.write_bytes(b"old")

        expect_error(TypeError, move)
        expect_error(TypeError, move, "destination", "extra")
        expect_error(TypeError, move, "destination", target="duplicate")
        expect_error(TypeError, move, 123)
        expect_error(TypeError, move, b"destination")
        expect_error(ValueError, move, "destination\x00suffix")
        expect_error(ValueError, getattr(MovePath(str(source) + "\x00"), name), destination)
        raw_target = "missing/../destination"
        error = expect_error(FileNotFoundError, move, raw_target)
        assert error.errno == errno.ENOENT
        assert error.filename == str(source) and error.filename2 == raw_target
        assert source.read_bytes() == b"new" and destination.read_bytes() == b"old"

        moved = move(target=TextPayload("./destination"))
        assert moved.__class__ is MovePath and str(moved) == "destination"
        assert not source.exists() and moved.read_bytes() == b"new"
        error = expect_error(FileNotFoundError, move, destination)
        assert error.errno == errno.ENOENT
        assert error.filename == str(source) and error.filename2 == str(destination)

        assert getattr(moved, name)(source) is source
        pure_target = PurePosixPath("destination")
        assert move(pure_target) is pure_target
        assert not source.exists() and destination.read_bytes() == b"new"

        source.write_bytes(b"constructor test")
        MovePath.reject_result = True
        try:
            expect_error(InjectedFailure, move, "destination")
        finally:
            MovePath.reject_result = False
        assert not source.exists() and destination.read_bytes() == b"constructor test"

        empty.mkdir()
        source.write_bytes(b"directory child")
        error = expect_error(IsADirectoryError, move, empty)
        assert error.errno == errno.EISDIR
        assert getattr(nested, name)(empty) is empty
        assert not nested.exists() and (empty / "source").read_bytes() == b"directory child"
        nested.mkdir()
        error = expect_error(OSError, getattr(nested, name), empty)
        assert error.errno in (errno.ENOTEMPTY, errno.EEXIST)
        assert nested.is_dir() and (empty / "source").is_file()

        assert getattr(mutation_dangling, name)(link) is link
        assert not mutation_dangling.exists(follow_symlinks=False)
        assert not link.exists() and stat.S_ISLNK(os.lstat(str(link))[stat.ST_MODE])
    finally:
        os.chdir(cwd)
        if link.exists(follow_symlinks=False):
            os.rename(str(link), str(mutation_dangling))
        for path in (source, destination, nested / "destination", empty / "source"):
            path.unlink(missing_ok=True)
        for directory in (empty, nested, parent):
            if directory.is_dir():
                directory.rmdir()


check_mkdir()
check_mkdir_error_precedence()
for operation_name in ("rename", "replace"):
    check_path_move(operation_name)
check_path_removal()
