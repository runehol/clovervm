import builtins
import sys
from sys import maxsize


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
    raises(TypeError, io.StringIO, newline=b"\n")
    raises(ValueError, io.StringIO, newline="invalid")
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


def test_truncate():
    text = io.StringIO("\U0001f600ab\r\ncd", newline="")
    snapshot = text.getvalue()
    text.seek(5)
    assert text.truncate() == 5
    assert text.tell() == 5
    assert text.getvalue() == "\U0001f600ab\r\n"
    text.seek(4)
    assert text.truncate(None) == 4
    assert text.getvalue() == "\U0001f600ab\r"
    assert text.truncate(Index()) == 2
    assert text.truncate(StoredInt(2)) == 2
    assert text.truncate(True) == 1
    assert text.getvalue() == "\U0001f600"
    assert text.tell() == 4
    assert text.truncate() == 4
    assert text.truncate(2**63 - 1) == 2**63 - 1
    assert text.getvalue() == "\U0001f600"

    raises(ValueError, text.truncate, -1)
    raises(ValueError, text.truncate, -(2**63))
    raises(OverflowError, text.truncate, 2**63)
    raises(OverflowError, text.truncate, -(2**63) - 1)
    raises(TypeError, text.truncate, 1.0)
    raises(TypeError, text.truncate, BadIndex())
    raises(TypeError, text.truncate, pos=1)
    raises(TypeError, text.truncate, 1, 2)
    assert text.tell() == 4
    assert text.getvalue() == "\U0001f600"
    assert text.truncate(0) == 0
    assert text.getvalue() == ""
    assert text.newlines == "\r\n"
    assert snapshot == "\U0001f600ab\r\ncd"

    raises(ValueError, text.truncate, ReentrantIndex(text))
    assert text.closed
    raises(ValueError, text.truncate)
    raises(ValueError, text.truncate, None)
    raises(ValueError, text.truncate, 0)
    raises(TypeError, text.truncate, 1.0)
    raises(OverflowError, text.truncate, 2**63)


def test_truncate_blocks():
    block = "x"
    for i in range(10):
        block += block
    content = block + block + "tail"
    content_size = len(content)

    # Shrink on a block boundary, within a written block, and in a sparse hole.
    for end in (1024, 1025, 3073):
        text = io.StringIO(content)
        text.seek(4097)
        text.write("old")
        assert text.truncate(end) == end
        assert text.tell() == 4100
        assert text.seek(0, 2) == end
        retained = text.getvalue()
        assert len(retained) == end
        assert retained[:content_size] == content[:end]
        assert retained[content_size:].count("\0") == max(0, end - content_size)
        text.seek(end + 2)
        text.write("!")
        assert text.getvalue() == retained + "\0\0!"
        text.seek(4100)
        text.write("?")
        text.seek(end + 3)
        gap = text.read()
        assert gap.count("\0") == 4100 - end - 3
        assert gap[-1] == "?"


def test_newline_modes():
    cases = (
        (None, "a\nb\nc\nd", ("a\n", "b\n", "c\n", "d"), ("\r", "\n", "\r\n")),
        ("", "a\rb\nc\r\nd", ("a\r", "b\n", "c\r\n", "d"), ("\r", "\n", "\r\n")),
        ("\n", "a\rb\nc\r\nd", ("a\rb\n", "c\r\n", "d"), None),
        ("\r", "a\rb\rc\r\rd", ("a\r", "b\r", "c\r", "\r", "d"), None),
        ("\r\n", "a\rb\r\nc\r\r\nd", ("a\rb\r\n", "c\r\r\n", "d"), None),
    )
    for case in cases:
        mode = case[0]
        text = io.StringIO("a\rb\nc\r\nd", newline=Text(mode) if mode is not None else None)
        assert text.getvalue() == case[1]
        assert text.tell() == 0
        assert text.newlines == case[3]
        for line in case[2]:
            assert text.readline() == line
        assert text.readline() == ""

    for mode in (None, ""):
        text = io.StringIO(newline=mode)
        assert text.newlines is None
        assert text.write("\r") == 1
        assert text.newlines == "\r"
        assert text.write("\n") == 1
        assert text.newlines == ("\r", "\n")
        assert text.write("\r\n") == 2
        assert text.newlines == ("\r", "\n", "\r\n")
        assert text.getvalue() == ("\n\n\n" if mode is None else "\r\n\r\n")
        assert text.tell() == (3 if mode is None else 4)

    text = io.StringIO(newline="\r\n")
    assert text.write("\n") == 1
    assert text.tell() == 2
    assert text.getvalue() == "\r\n"
    assert text.seek(0) == 0
    assert text.readline(1) == "\r"
    assert text.readline() == "\n"


def test_newline_errors():
    surrogate = chr(55296)
    for newline in (surrogate, "\r\0" + surrogate):
        raises(UnicodeEncodeError, io.StringIO, newline=newline)
    assert io.StringIO("a\n", newline="\r\0extra").getvalue() == "a\r"
    for mode in (None, ""):
        text = io.StringIO(newline=mode)
        text.seek(2**63 - 1)
        raises(OverflowError, text.write, "\r\n")
        assert text.newlines == "\r\n"
        assert text.tell() == 2**63 - 1
        assert text.getvalue() == ""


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
    # Place CR and LF in different storage blocks, including when a limit splits
    # them. Doubling works on both reference Python and CloverVM.
    block = "x"
    for i in range(10):
        block += block
    prefix = block[:-1]
    for mode in ("", "\r\n"):
        text = io.StringIO(prefix + ("\r\n" if mode == "" else "\n") + "tail", newline=mode)
        assert text.readline() == prefix + "\r\n"
        assert text.tell() == 1025
        assert text.readline() == "tail"
        assert text.seek(1023) == 1023
        assert text.readline(0) == ""
        assert text.readline(1) == "\r"
        tail = "\n" if mode == "" else "\ntail"
        assert text.readline() == tail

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


def test_sparse_readline_and_size_overflow():
    first_delimiter = 1023
    first_line_end = first_delimiter + 2
    end = first_line_end + maxsize + 3
    for mode in ("", "\r\n"):
        text = io.StringIO(newline=mode)
        # Write the farther delimiter first to exercise block ordering.
        newline = "\r\n" if mode == "" else "\n"
        assert text.seek(end - 3) == end - 3
        text.write(newline + "z")
        assert text.tell() == end
        assert text.seek(first_delimiter) == first_delimiter
        text.write(newline)
        assert text.seek(0) == 0
        line = text.readline()
        assert line.count("\0") == first_delimiter and line.endswith("\r\n")
        assert text.tell() == first_line_end

        for method in (text.getvalue, text.read, text.readline, text.__next__):
            raises(OverflowError, method)
            assert text.tell() == first_line_end
        raises(OverflowError, text.read, maxsize + 1)
        assert text.tell() == first_line_end
        assert text.read(2) == "\0\0"
        assert text.seek(end - 3) == end - 3
        assert text.readline() == "\r\n"
        assert text.read() == "z"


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
test_truncate()
test_truncate_blocks()
test_newline_modes()
test_newline_errors()
test_internal_lengths()
test_block_boundaries()
if sys.implementation.name == "clovervm":
    test_sparse_readline_and_size_overflow()
test_capture()
test_exceptional_context()
test_close_receiver()
