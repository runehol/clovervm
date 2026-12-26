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


saved_umask = os.umask(PRIVATE_UMASK)
try:
    directory = tempfile.mkdtemp(prefix="clover-tempfile-test-")
    try:
        check_signatures(directory)
        check_errors(directory)
        check_collisions(directory)
        check_default_directory(directory)
        check_restrictive_umask(directory)
    finally:
        os.rmdir(directory)
finally:
    os.umask(saved_umask)
