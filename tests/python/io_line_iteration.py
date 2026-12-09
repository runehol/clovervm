import os

from io import BufferedReader, FileIO, IOBase, StringIO, TextIOWrapper


def expect(error_type, operation, *args):
    try:
        operation(*args)
    except error_type:
        return
    raise AssertionError("expected " + error_type.__name__)


class Sized:
    def __init__(self, size):
        self.size = size

    def __len__(self):
        return self.size


class Custom(IOBase):
    def readline(self):
        return self.line


custom = Custom()
custom.line = Sized(1)
assert iter(custom) is custom
assert next(custom) is custom.line
custom.line = Sized(0)
assert next(custom, None) is None
custom.line = None
expect(TypeError, next, custom)
custom.close()
expect(ValueError, iter, custom)

for stream_type in (BufferedReader, StringIO):
    uninitialized = stream_type.__new__(stream_type)
    expect(ValueError, iter, uninitialized)
    expect(ValueError, next, uninitialized)


def check_files(path):
    with FileIO(path, "w") as stream:
        stream.write(b"ab\n\ncdefgh\ntail")

    with FileIO(path) as stream:
        assert iter(stream) is stream
        assert stream.readline(1) == b"a"
        assert next(stream) == b"b\n"
        assert stream.tell() == 3
        assert stream.read(1) == b"\n"
        assert list(stream) == [b"cdefgh\n", b"tail"]
        assert next(stream, None) is None
        stream.seek(0)
        assert next(stream) == b"ab\n"
    expect(ValueError, iter, stream)
    expect(ValueError, next, stream)

    with BufferedReader(FileIO(path), 4) as stream:
        assert iter(stream) is stream
        assert next(stream) == b"ab\n"
        assert stream.tell() == 3
        assert stream.readline() == b"\n"
        assert stream.read(1) == b"c"
        assert stream.readline(4) == b"defg"
        assert next(stream) == b"h\n"
        assert list(stream) == [b"tail"]
        assert stream.tell() == 15
        stream.seek(0)
        assert next(stream) == b"ab\n"
    expect(ValueError, iter, stream)
    expect(ValueError, next, stream)

    class BadBuffered(BufferedReader):
        def readline(self):
            return bytearray(b"a")

    with BadBuffered(FileIO(path), 4) as stream:
        expect(OSError, next, stream)

    with BufferedReader(FileIO(path), 4) as stream:
        assert stream.read(1) == b"a"
        stream.raw.close()
        expect(ValueError, iter, stream)
        assert next(stream) == b"b\n"
        assert next(stream) == b"\n"
        expect(ValueError, next, stream)

    with FileIO(path, "w") as stream:
        stream.write("\u03b1\r\n\r\u03b2\n\u5c3e".encode("utf-8"))

    for stream in (StringIO("\u03b1\r\n\r\u03b2\n\u5c3e", newline=""),
                   TextIOWrapper(BufferedReader(FileIO(path), 2), newline="")):
        with stream:
            assert iter(stream) is stream
            assert next(stream) == "\u03b1\r\n"
            assert stream.readline() == "\r"
            assert stream.read(1) == "\u03b2"
            assert list(stream) == ["\n", "\u5c3e"]
            assert next(stream, None) is None
        expect(ValueError, iter, stream)
        expect(ValueError, next, stream)


    class Line(str):
        def __len__(self):
            raise AssertionError("line length override invoked")


    class DerivedString(StringIO):
        def readline(self):
            return self.line


    class DerivedText(TextIOWrapper):
        def readline(self):
            return self.line


    for stream in (DerivedString(), DerivedText(BufferedReader(FileIO(path)))):
        with stream:
            stream.line = Line("ab")
            assert next(stream) is stream.line
            stream.line = Line("")
            assert next(stream, None) is None
            stream.line = b"bad"
            expect(OSError, next, stream)

    stream = DerivedText(BufferedReader(FileIO(path)))
    stream.line = "override"
    stream.close()
    expect(ValueError, iter, stream)
    assert next(stream) == "override"

    stream = DerivedString()
    stream.line = "override"
    stream.close()
    expect(ValueError, iter, stream)
    expect(ValueError, next, stream)

path = "clover-io-line-iteration-" + str(os.getpid())
try:
    check_files(path)
finally:
    os.unlink(path)
