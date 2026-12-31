import errno
import io
import os
import tempfile


MODE_MASK = 511  # 0o777
FILE_MODE = 384  # 0o600
DIRECTORY_MODE = 448  # 0o700
PRIVATE_UMASK = 63  # 0o077


class TextFlag:
    def __init__(self, calls):
        self.calls = calls

    def __bool__(self):
        self.calls.append("text")
        return True


def check_signatures(directory):
    calls = []
    result = tempfile.mkstemp(".tail", "\u03c0XX", directory, TextFlag(calls))
    fd = result[0]
    path = result[1]
    try:
        with io.FileIO(fd, "rb+") as raw:
            assert raw.fileno() == fd
            assert raw.write(b"round trip") == 10
            raw.seek(0)
            assert raw.read(10) == b"round trip"
        try:
            io.FileIO(fd, "rb+")
            assert False
        except OSError as error:
            assert error.errno == errno.EBADF
        assert calls == ["text"]
        assert os.path.dirname(path) == directory
        assert os.path.basename(path).startswith("\u03c0XX")
        assert path.endswith(".tail")
        assert os.stat(path)[0] & MODE_MASK == FILE_MODE
    finally:
        os.unlink(path)

    relative = os.path.relpath(directory)
    path = tempfile.mkdtemp(dir=relative, suffix=".tail", prefix="dirXX")
    try:
        assert os.path.dirname(path) == directory
        assert os.path.basename(path).startswith("dirXX")
        assert path.endswith(".tail")
        assert os.stat(path)[0] & MODE_MASK == DIRECTORY_MODE
    finally:
        os.rmdir(path)
    try:
        tempfile.mkdtemp(dir=directory, text=True)
        assert False
    except TypeError:
        pass


def check_errors(directory):
    missing = os.path.join(directory, "missing")
    parent_file = os.path.join(directory, "parent-file")
    with io.FileIO(parent_file, "xb") as existing:
        existing.write(b"intact")
    try:
        for create in (tempfile.mkstemp, tempfile.mkdtemp):
            for invalid in (b"bytes", 1, object()):
                try:
                    create(prefix=invalid, dir=directory)
                    assert False
                except TypeError:
                    pass
            try:
                create(prefix="null\0", dir=directory)
                assert False
            except ValueError:
                pass
            try:
                create(dir=missing, prefix="child-")
                assert False
            except FileNotFoundError as error:
                assert error.errno == errno.ENOENT
                assert error.filename.startswith(missing + "/child-")
            try:
                create(dir=parent_file)
                assert False
            except NotADirectoryError as error:
                assert error.errno == errno.ENOTDIR
                assert os.path.dirname(error.filename) == parent_file
        entries = os.listdir(directory)
        assert len(entries) == 1 and entries[0] == "parent-file"
    finally:
        os.unlink(parent_file)


def check_collisions(directory):
    original = tempfile._random_name
    existing = os.path.join(directory, "taken")
    with io.FileIO(existing, "xb") as raw:
        raw.write(b"intact")
    try:
        picks = ["taken", "new-file"]

        def pick():
            return picks.pop(0)

        tempfile._random_name = pick
        result = tempfile.mkstemp(prefix="", dir=directory)
        fd = result[0]
        path = result[1]
        try:
            with io.FileIO(fd, "rb+") as raw:
                assert raw.read(1) == b""
            assert os.path.basename(path) == "new-file"
        finally:
            os.unlink(path)

        picks = ["taken", "new-dir"]
        path = tempfile.mkdtemp(prefix="", dir=directory)
        try:
            assert os.path.basename(path) == "new-dir"
        finally:
            os.rmdir(path)

        def taken():
            return "taken"

        tempfile._random_name = taken
        for create in (tempfile.mkstemp, tempfile.mkdtemp):
            try:
                create(prefix="", dir=directory)
                assert False
            except FileExistsError as error:
                assert error.errno == errno.EEXIST
                assert error.filename is None
        with io.FileIO(existing, "rb") as raw:
            assert raw.read(6) == b"intact"
    finally:
        tempfile._random_name = original
        os.unlink(existing)


def check_default_directory(directory):
    saved_tempdir = tempfile.tempdir
    variables = ("TMPDIR", "TEMP", "TMP")
    saved_environment = []
    for name in variables:
        saved_environment.append(os.getenv(name))
    candidates = []
    try:
        for index in range(3):
            candidate = os.path.join(directory, variables[index])
            os.mkdir(candidate)
            candidates.append(candidate)
            os.putenv(variables[index], candidate)

        tempfile.tempdir = None
        assert tempfile.gettempdir() == candidates[0]
        os.putenv("TMPDIR", os.path.join(directory, "missing"))
        assert tempfile.gettempdir() == candidates[0]
        tempfile.tempdir = None
        os.putenv("TEMP", os.path.relpath(candidates[1]))
        assert tempfile.gettempdir() == candidates[1]

        result = tempfile.mkstemp()
        fd = result[0]
        path = result[1]
        try:
            io.FileIO(fd, "rb+").close()
            assert os.path.dirname(path) == candidates[1]
            assert os.path.basename(path).startswith("tmp")
        finally:
            os.unlink(path)
        tempfile.tempdir = candidates[2]
        path = tempfile.mkdtemp()
        try:
            assert os.path.dirname(path) == candidates[2]
            assert os.path.basename(path).startswith("tmp")
        finally:
            os.rmdir(path)
        for candidate in candidates:
            assert not os.listdir(candidate)
    finally:
        tempfile.tempdir = saved_tempdir
        for index in range(3):
            value = saved_environment[index]
            if value is None:
                os.unsetenv(variables[index])
            else:
                os.putenv(variables[index], value)
        for candidate in candidates:
            os.rmdir(candidate)


def check_restrictive_umask(directory):
    saved_umask = os.umask(MODE_MASK)
    try:
        result = tempfile.mkstemp(dir=directory)
        fd = result[0]
        path = result[1]
        try:
            io.FileIO(fd, "rb+").close()
            assert os.stat(path)[0] & MODE_MASK == 0
        finally:
            os.unlink(path)
        path = tempfile.mkdtemp(dir=directory)
        try:
            assert os.stat(path)[0] & MODE_MASK == 0
        finally:
            os.rmdir(path)
    finally:
        os.umask(saved_umask)


def assert_fd_closed(fd):
    try:
        file = io.FileIO(fd, "rb+")
    except OSError as error:
        assert error.errno == errno.EBADF
    else:
        file.close()
        assert False, "temporary file descriptor is still open"


def check_named_lifecycle(directory):
    for delete in (True, False):
        for delete_on_close in (True, False):
            file = tempfile.NamedTemporaryFile(
                buffering=0, suffix=".bin", prefix="named-", dir=directory,
                delete=delete, delete_on_close=delete_on_close,
            )
            name = file.name
            fd = file.fileno()
            try:
                with file as entered:
                    assert entered is file
                    assert file.file.name == name
                    assert file.mode == "rb+"
                    assert not file.closed
                    assert file.readable() and file.writable() and file.seekable()
                    assert not file.isatty()
                    assert os.path.basename(name).startswith("named-")
                    assert name.endswith(".bin")
                    assert os.stat(name)[0] & MODE_MASK == FILE_MODE
                    assert file.write(b"a\nb\n") == 4
                    assert file.tell() == 4
                    file.flush()
                    file.seek(0)
                    assert file.readline() == b"a\n"
                    assert list(file) == [b"b\n"]
                    file.seek(0)
                    data = bytearray(1)
                    assert file.readinto(data) == 1 and data == bytearray(b"a")
                    assert file.read(1) == b"\n"
                    assert file.readall() == b"b\n"
                    with io.FileIO(name, "rb") as second:
                        file.close()
                        file.close()
                        assert file.closed
                        assert os.path.exists(name) == (not delete or not delete_on_close)
                        assert second.read(4) == b"a\nb\n"
                    if os.path.exists(name):
                        with io.FileIO(name, "rb") as reopened:
                            assert reopened.read(1) == b"a"
                assert_fd_closed(fd)
                assert os.path.exists(name) == (not delete)
                try:
                    with file:
                        assert False
                except ValueError:
                    pass
            finally:
                file.close()
                if os.path.exists(name):
                    os.unlink(name)

    try:
        with tempfile.NamedTemporaryFile(buffering=0, dir=directory) as file:
            name = file.name
            fd = file.fileno()
            file.file.close()
            assert file.closed
            assert os.path.exists(name)
            raise RuntimeError("body")
    except RuntimeError as error:
        assert str(error) == "body"
    assert_fd_closed(fd)
    assert not os.path.exists(name)

    file = tempfile.NamedTemporaryFile(buffering=0, dir=directory)
    name = file.name
    fd = file.fileno()
    with io.FileIO(name, "rb") as second:
        file.file = second
        file.name = os.path.join(directory, "replacement-name")
        file.close()
        assert_fd_closed(fd)
        assert not second.closed
        assert not os.path.exists(name)


def check_named_arguments(directory):
    class Mode(str):
        def count(self, sub):
            assert False, "validation called an overridden count"

    class Buffering(int):
        def __ne__(self, other):
            assert False, "validation called an overridden comparison"

    with tempfile.NamedTemporaryFile(Mode("w+b"), Buffering(0), dir=directory):
        pass

    for mode in ("rb", "wb", "xb", "ab", "b+r", "+bw", "ab+"):
        with tempfile.NamedTemporaryFile(mode, 0, None, None, "", "", directory) as file:
            assert file.readable() == ("r" in mode or "+" in mode)
            assert file.writable() == ("r" not in mode or "+" in mode)

    invalid_values = (
        ({}, ValueError),
        ({"buffering": 2}, ValueError),
        ({"buffering": Buffering(2)}, ValueError),
        ({"buffering": "0"}, TypeError),
        ({"mode": "w"}, ValueError),
        ({"mode": "wbb"}, ValueError),
        ({"mode": "wrb"}, ValueError),
        ({"mode": "rtb"}, ValueError),
        ({"mode": 1}, TypeError),
        ({"encoding": "utf-8"}, ValueError),
        ({"newline": ""}, ValueError),
        ({"errors": "strict"}, ValueError),
    )
    for case in invalid_values:
        kwargs = case[0]
        options = {"dir": directory}
        if kwargs:
            options["buffering"] = 0
            options.update(kwargs)
        try:
            tempfile.NamedTemporaryFile(**options)
            assert False
        except Exception as error:
            assert isinstance(error, case[1])
        assert not os.listdir(directory)
    try:
        tempfile.NamedTemporaryFile("wb", 0, None, None, "", "", directory,
                                    True, None, False)
        assert False
    except TypeError:
        pass
    assert not os.listdir(directory)


def check_named_unlink_errors(directory):
    for delete_on_close in (True, False):
        with tempfile.NamedTemporaryFile(
            buffering=0, dir=directory, delete_on_close=delete_on_close,
        ) as file:
            os.unlink(file.name)
            file.close()
        assert file.closed

        file = tempfile.NamedTemporaryFile(
            buffering=0, dir=directory, delete_on_close=delete_on_close,
        )
        name = file.name
        fd = file.fileno()
        os.unlink(name)
        os.mkdir(name)
        try:
            try:
                if delete_on_close:
                    file.close()
                else:
                    with file:
                        pass
                assert False
            except OSError as error:
                assert error.errno in (errno.EPERM, errno.EISDIR)
                assert error.filename == name
            assert file.closed
            assert_fd_closed(fd)
        finally:
            os.rmdir(name)
        with io.FileIO(name, "xb"):
            pass
        try:
            file.close()
            file.__exit__(None, None, None)
            assert os.path.exists(name)
        finally:
            os.unlink(name)


def check_named_close_errors(directory):
    for explicit_close in (True, False):
        file = tempfile.NamedTemporaryFile(buffering=0, dir=directory)
        name = file.name
        tempfile._close_fd(file.fileno())
        try:
            try:
                if explicit_close:
                    file.close()
                else:
                    with file:
                        pass
                assert False
            except OSError as error:
                assert error.errno == errno.EBADF
            assert file.closed
            assert os.path.exists(name) == (not explicit_close)
        finally:
            if os.path.exists(name):
                os.unlink(name)


def check_named_rollback(directory):
    original_mkstemp = tempfile.mkstemp
    original_file_io = tempfile._FileIO
    original_wrapper = tempfile._TemporaryFileWrapper

    def fail_adoption(fd, mode):
        raise RuntimeError("adoption")

    def fail_wrapper(file, name, delete, delete_on_close):
        raise RuntimeError("wrapper")

    for fail_before_adoption in (True, False):
        result = original_mkstemp(dir=directory)
        fd = result[0]
        name = result[1]

        def created(suffix, prefix, dir):
            return fd, name

        tempfile.mkstemp = created
        if fail_before_adoption:
            tempfile._FileIO = fail_adoption
        else:
            tempfile._TemporaryFileWrapper = fail_wrapper
        try:
            try:
                tempfile.NamedTemporaryFile(buffering=0, delete=False)
                assert False
            except RuntimeError as error:
                assert str(error) == ("adoption" if fail_before_adoption else "wrapper")
            assert_fd_closed(fd)
            assert not os.path.exists(name)
        finally:
            tempfile.mkstemp = original_mkstemp
            tempfile._FileIO = original_file_io
            tempfile._TemporaryFileWrapper = original_wrapper


saved_umask = os.umask(PRIVATE_UMASK)
try:
    directory = tempfile.mkdtemp(prefix="clover-tempfile-test-")
    try:
        check_signatures(directory)
        check_errors(directory)
        check_collisions(directory)
        check_default_directory(directory)
        check_restrictive_umask(directory)
        check_named_lifecycle(directory)
        check_named_arguments(directory)
        check_named_unlink_errors(directory)
        check_named_close_errors(directory)
        check_named_rollback(directory)
    finally:
        os.rmdir(directory)
finally:
    os.umask(saved_umask)
