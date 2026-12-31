import builtins
import os
import sys
import tempfile

# Bootstrap must make bare open usable independently of an explicit io import.
assert open is builtins.open
with open(os.devnull, "rb", buffering=0) as bootstrap_stream:
    assert bootstrap_stream.read(1) == b""

import io
from pathlib import Path

assert io.open is builtins.open


def expect_error(cls, path, mode, **options):
    try:
        with open(path, mode, **options):
            pass
    except cls as error:
        assert error.__class__ is cls
        return str(error)
    assert False, "open should have failed"


def contents(path):
    with open(path, "rb") as stream:
        return stream.read()


def seed(path):
    with open(path, "wb") as stream:
        stream.write(b"seed")


class StoredMode(str):
    def __str__(self):
        raise AssertionError("open should use the stored string")

    def __getitem__(self, index):
        raise AssertionError("open should use the stored string")


class BufferSize:
    def __index__(self):
        return 2


class ObservedPath(Path):
    def __fspath__(self):
        self.resolutions += 1
        return Path.__fspath__(self)


def check_path_resolution(path):
    seed(path)
    observed = ObservedPath(path)
    observed.resolutions = 0
    for case in (
        (TypeError, {"encoding": 123}),
        (TypeError, {"buffering": "bad"}),
        (ValueError, {"errors": "\0"}),
        (UnicodeEncodeError, {"newline": "\ud800"}),
    ):
        expect_error(case[0], observed, "w", **case[1])
        try:
            with observed.open("w", **case[1]):
                pass
        except case[0]:
            pass
        else:
            assert False, "Path.open should reject malformed options"
    assert observed.resolutions == 0 and contents(path) == b"seed"

    expect_error(ValueError, observed, "wb", encoding="utf-8")
    assert observed.resolutions == 1 and contents(path) == b"seed"
    expect_error(LookupError, observed, "w", encoding="unknown-probe-codec")
    assert observed.resolutions == 2 and contents(path) == b""

    with observed.open("w", encoding="utf-8") as stream:
        assert stream.name == path and stream.write("ok") == 2
    assert observed.resolutions == 3 and contents(path) == b"ok"

    class BadPath:
        def __fspath__(self):
            return 1

    expect_error(TypeError, BadPath(), "w")


def check_streams(path):
    with open(file=path, mode=StoredMode("tw"), buffering=1, encoding="utf-8",
              errors="strict", newline="\r\n") as stream:
        assert stream.__class__ is io.TextIOWrapper
        assert stream.mode == "tw" and stream.name == path
        assert stream.line_buffering
        assert stream.write("a\u00e9\n") == 3
        assert contents(path) == b"a\xc3\xa9\r\n"
        buffer = stream.buffer
        raw = buffer.raw
    assert stream.closed and buffer.closed and raw.closed
    with io.open(path, encoding="utf-8") as stream:
        assert stream.read() == "a\u00e9\n"

    for access in ("r", "w", "a", "x"):
        for mode in (access, access + "t", "t" + access, access + "b", "b" + access):
            seed(path)
            if access == "x":
                os.unlink(path)
            binary = "b" in mode
            encoding = None if binary else "utf-8"
            with open(path, mode, buffering=BufferSize(), encoding=encoding) as stream:
                if not binary:
                    assert stream.__class__ is io.TextIOWrapper and stream.mode == mode
                elif access == "r":
                    assert stream.__class__ is io.BufferedReader and stream.mode == "rb"
                else:
                    assert stream.__class__ is io.BufferedWriter and stream.mode == access + "b"
                if access == "r":
                    assert stream.read() == (b"seed" if binary else "seed")
                else:
                    assert stream.write(b"!" if binary else "!") == 1
            expected = b"seed" if access == "r" else b"!"
            if access == "a":
                expected = b"seed!"
            assert contents(path) == expected

    with open(path, "br", buffering=False) as raw:
        assert raw.__class__ is io.FileIO and raw.read(1) == b"!"
    with open(path, "rb", buffering=-2) as stream:
        assert stream.__class__ is io.BufferedReader


def check_errors(path):
    seed(path)
    expect_error(TypeError, path, "wq", encoding=123)
    expect_error(TypeError, path, "w", buffering="bad", encoding=123)
    expect_error(OverflowError, path, "w", buffering=1 << 31, encoding=123)
    expect_error(ValueError, path, "w\0", buffering="bad")
    expect_error(ValueError, path, "w", errors="\0")
    expect_error(UnicodeEncodeError, path, "w", newline="\ud800")
    expect_error(TypeError, path, "wb", encoding="bad", errors=123)
    message = expect_error(ValueError, path, "wb", encoding="bad", errors="", newline="?")
    assert "encoding" in message
    assert "errors" in expect_error(ValueError, path, "bw", errors="", newline="?")
    assert "newline" in expect_error(ValueError, path, "wb", newline="")
    for mode in ("ww", "wtb", "wr", "wq", ""):
        expect_error(ValueError, path, mode)
    expect_error(UnicodeEncodeError, path + "\ud800", "w", closefd=False)
    expect_error(UnicodeEncodeError, path + "\ud800", "w")
    assert not os.path.exists(path + "\ud800")
    message = expect_error(ValueError, path + "\0", "w", closefd=False)
    assert "null" in message
    expect_error(ValueError, path, "w", closefd=False, buffering=0, encoding="unknown")
    expect_error(FileExistsError, path, "x", buffering=0, encoding="unknown")
    assert contents(path) == b"seed"

    message = expect_error(ValueError, path, "w", buffering=0, encoding="unknown", newline="?")
    assert "unbuffered" in message and contents(path) == b""
    seed(path)
    message = expect_error(ValueError, path, "w", encoding="unknown", newline="?")
    assert "newline" in message and contents(path) == b""
    seed(path)
    expect_error(LookupError, path, "w", encoding="unknown")
    assert contents(path) == b""

    for mode in ("w", "a", "x"):
        os.unlink(path)
        expect_error(TypeError, path, mode, encoding=123)
        assert not os.path.exists(path)
        expect_error(ValueError, path, mode, newline="?")
        assert contents(path) == b""
    os.unlink(path)
    expect_error(FileNotFoundError, path, "r", newline="?")


def check_clover_limits(path):
    seed(path)
    for case in (("wb", {"buffering": 1}), ("w+", {}), ("w", {"opener": object()})):
        mode = case[0]
        options = case[1]
        error = ValueError if mode == "wb" else NotImplementedError
        expect_error(error, path, mode, **options)
        assert contents(path) == b"seed"
    expect_error(TypeError, 0, "r")
    expect_error(TypeError, b"file", "r")
    expect_error(UnicodeEncodeError, path + "\udcff", "w")
    assert not os.path.exists(path + "\udcff")
    expect_error(LookupError, path, "w", errors="ignore")
    assert contents(path) == b""


directory = tempfile.mkdtemp()
path = os.path.join(directory, "open-fixture")
try:
    check_streams(path)
    check_errors(path)
    check_path_resolution(path)
    if sys.implementation.name == "clovervm":
        check_clover_limits(path)
finally:
    if os.path.exists(path):
        os.unlink(path)
    os.rmdir(directory)
