import builtins
import sys


original_len = builtins.len
try:
    builtins.len = lambda value: 1024
    import io
finally:
    builtins.len = original_len


def raises(error, method, *args, **kwargs):
    try:
        method(*args, **kwargs)
    except error:
        return
    raise AssertionError("expected an exception")


class Text(str):
    def __getitem__(self, index):
        raise AssertionError("string subclass indexing")

    def __len__(self):
        raise AssertionError("string subclass length")

    def __str__(self):
        raise AssertionError("string subclass conversion")


class Index:
    def __index__(self):
        return 2


class BadIndex:
    def __index__(self):
        return "2"


class StoredInt(int):
    def __index__(self):
        raise AssertionError("integer subclass conversion")


def test_cursor_and_errors():
    stream = io.StringIO(initial_value=Text("\U0001f600abc"))
    assert isinstance(stream, io.TextIOBase)
    assert isinstance(stream, io.IOBase)
    assert stream.readable() and stream.writable() and stream.seekable()
    assert stream.encoding is None and stream.errors is None
    assert not stream.closed and not stream.isatty()
    raises(io.UnsupportedOperation, stream.fileno)
    raises(AttributeError, setattr, stream, "closed", True)
    assert stream.tell() == 0
    assert stream.read(0) == ""
    assert stream.read(1) == "\U0001f600"
    assert stream.tell() == 1
    snapshot = stream.getvalue()
    assert stream.write(Text("X")) == 1
    assert snapshot == "\U0001f600abc"
    assert stream.getvalue() == "\U0001f600Xbc"
    assert stream.tell() == 2
    assert stream.seek(0, 1) == 2
    assert stream.seek(0, 2) == 4
    assert stream.readline() == stream.read() == ""
    assert stream.tell() == 4
    assert stream.seek(7) == 7
    assert stream.read() == stream.readline() == ""
    assert stream.write("") == 0
    assert stream.getvalue() == "\U0001f600Xbc"
    assert stream.tell() == 7
    assert stream.write("z") == 1
    assert stream.tell() == 8
    assert stream.getvalue() == "\U0001f600Xbc\0\0\0z"
    assert stream.seek(Index()) == 2
    assert stream.seek(0, Index()) == 8
    assert stream.seek(StoredInt(2)) == 2
    assert stream.read(Index()) == "bc"
    assert stream.seek(True) == 1
    assert stream.readline(Index()) == "Xb"
    assert stream.read(None) == "c\0\0\0z"
    assert stream.seek(1) == 1
    assert stream.readline(None) == "Xbc\0\0\0z"
    assert stream.seek(0) == 0
    assert stream.read(-2) == stream.getvalue()

    assert io.StringIO(None).getvalue() == ""
    raises(TypeError, io.StringIO, b"x")
    raises(TypeError, stream.write, b"x")
    raises(TypeError, stream.read, 1.0)
    raises(TypeError, stream.readline, BadIndex())
    raises(TypeError, stream.seek, 0, None)
    raises(TypeError, stream.read, size=1)
    raises(TypeError, stream.readline, size=1)
    raises(TypeError, stream.write, s="x")
    raises(TypeError, stream.seek, pos=0)
    raises(ValueError, stream.seek, -1)
    raises(ValueError, stream.seek, 0, 3)
    raises(OSError, stream.seek, 1, 1)
    raises(OSError, stream.seek, -1, 2)
    raises(OverflowError, stream.seek, 0, 2**31)
    raises(OverflowError, stream.read, 2**63)
    raises(OverflowError, stream.seek, 2**63)
    assert stream.seek(2**63 - 1) == 2**63 - 1
    assert stream.read() == stream.readline() == ""
    assert stream.write("") == 0
    raises(OverflowError, stream.write, "x")
    assert stream.tell() == 2**63 - 1
    assert stream.getvalue() == "\U0001f600Xbc\0\0\0z"


class ReentrantIndex:
    def __init__(self, target):
        self.target = target

    def __index__(self):
        self.target.close()
        return 1


def test_reentrant_index():
    other = io.StringIO("text")
    raises(ValueError, other.read, ReentrantIndex(other))
    assert other.closed


def test_newline_modes():
    text = io.StringIO("a\rb\nc\r\nd")
    assert text.getvalue() == "a\rb\nc\r\nd"
    assert text.readline() == "a\rb\n"
    assert text.readline() == "c\r\n"
    assert text.readline() == "d"
    assert text.readline() == ""


def test_internal_lengths():
    text = io.StringIO("abcd")
    text.seek(1)
    try:
        builtins.len = lambda value: 0
        assert text.write("X") == 1
    finally:
        builtins.len = original_len
    assert text.tell() == 2
    assert text.getvalue() == "aXcd"



def test_block_boundaries():
    # Doubling works on both reference Python and CloverVM.
    block = "x"
    for i in range(10):
        block += block
    prefix = block[:-1]
    text = io.StringIO(block + block + "tail")
    assert text.seek(1023) == 1023
    assert text.write("A\0B") == 3
    assert text.seek(1022) == 1022
    assert text.read(5) == "xA\0Bx"
    assert text.getvalue() == prefix + "A\0B" + block[2:] + "tail"
    assert text.seek(4096) == 4096
    assert text.write("z") == 1
    assert text.seek(4094) == 4094
    assert text.read() == "\0\0z"


def test_capture():
    orig_exists = hasattr(sys, "stdout")
    if orig_exists:
        orig_stdout = sys.stdout
    with io.StringIO() as capture:
        try:
            sys.stdout = capture
            for i in range(2050):
                assert sys.stdout.write("x") == 1
            sys.stdout.flush()
            captured = capture.getvalue()
            assert len(captured) == captured.count("x") == 2050
            assert capture.tell() == 2050
        finally:
            if orig_exists:
                sys.stdout = orig_stdout
            else:
                del sys.stdout
    assert capture.closed
    assert capture.close() is None
    assert capture.flush() is None
    raises(ValueError, capture.__enter__)
    raises(ValueError, capture.read)
    raises(ValueError, capture.readline, 0)
    raises(ValueError, capture.getvalue)
    raises(ValueError, capture.tell)
    raises(ValueError, capture.seek, 0, 3)
    raises(ValueError, capture.write, "")
    raises(ValueError, capture.readable)
    raises(ValueError, capture.writable)
    raises(ValueError, capture.seekable)
    raises(ValueError, getattr, capture, "newlines")
    raises(TypeError, capture.read, 1.0)
    raises(TypeError, capture.write, b"")
    raises(OverflowError, capture.seek, 2**63)


class BodyError(Exception):
    pass


def exceptional_context(stream):
    with stream:
        raise BodyError()


def test_exceptional_context():
    other = io.StringIO()
    raises(BodyError, exceptional_context, other)
    assert other.closed


class ForeignStream:
    pass


def test_close_receiver():
    other = ForeignStream()
    raises(TypeError, io.StringIO.close, other)
    raises(TypeError, io.StringIO.flush, other)
    assert not hasattr(other, "_blocks")


test_cursor_and_errors()
test_reentrant_index()
test_newline_modes()
test_internal_lengths()
test_block_boundaries()
test_capture()
test_exceptional_context()
test_close_receiver()
