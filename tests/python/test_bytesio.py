import io
import sys


def raises(error, method, *args, **kwargs):
    try:
        method(*args, **kwargs)
    except error:
        return
    raise AssertionError("expected an exception")


class StoredBytes(bytes):
    def __len__(self):
        raise AssertionError("bytes subclass length")

    def __getitem__(self, index):
        raise AssertionError("bytes subclass indexing")

    def __bytes__(self):
        raise AssertionError("bytes subclass conversion")


class Index:
    def __index__(self):
        return 2


class ClosingIndex:
    def __init__(self, stream):
        self.stream = stream
        self.calls = 0

    def __index__(self):
        self.calls += 1
        self.stream.close()
        return 0


def test_sparse_writes_and_snapshots():
    source = bytearray(b"abc")
    stream = io.BytesIO(initial_bytes=source)
    source[0] = 90
    assert stream.tell() == 0
    before = stream.getvalue()
    assert before == b"abc"

    # Cross a block boundary and leave an entirely unwritten block.
    assert stream.seek(1023) == 1023
    assert stream.write(b"") == 0
    assert stream.tell() == 1023
    assert stream.getvalue() == before
    assert stream.write(StoredBytes(b"xy")) == 2
    assert stream.seek(3073) == 3073
    assert stream.write(source) == 3
    source[0] = 88
    expected = b"".join((b"abc", bytes(1020), b"xy", bytes(2048), b"Zbc"))
    snapshot = stream.getvalue()
    assert snapshot.__class__ is bytes
    assert snapshot == expected
    assert before == b"abc"
    assert stream.tell() == 3076

    assert stream.seek(1022) == 1022
    assert stream.read1(4) == b"\0xy\0"
    assert stream.seek(1023) == 1023
    assert stream.write(b"uvw") == 3
    assert stream.truncate(1025) == 1025
    assert stream.tell() == 1026 and stream.read() == b""
    assert stream.truncate(None) == 1026 and stream.tell() == 1026
    assert stream.write(b"!") == 1
    assert stream.seek(1022) == 1022
    assert stream.read(None) == b"\0uv\0!"
    stream.close()
    assert snapshot == expected


def test_positions_and_calls():
    stream = io.BytesIO(StoredBytes(b"abcdef"))
    assert stream.read(Index()) == b"ab"
    assert stream.read(0) == b"" and stream.tell() == 2
    assert stream.seek(-1, 1) == 1
    assert stream.seek(-10, Index()) == 0
    assert stream.seek(-1, 2) == 5
    assert stream.read(-2) == b"f"
    assert stream.truncate(Index()) == 2
    assert stream.tell() == 6 and stream.getvalue() == b"ab"
    assert io.BytesIO(None).getvalue() == b""

    raises(TypeError, io.BytesIO, [1, 2])
    raises(TypeError, io.BytesIO, initial_value=b"a")
    raises(TypeError, stream.write, "a")
    raises(TypeError, stream.write, b=b"a")
    raises(TypeError, stream.read, size=1)
    raises(TypeError, stream.read1, size=1)
    raises(TypeError, stream.seek, pos=0)
    raises(TypeError, stream.seek, None)
    raises(TypeError, stream.truncate, size=0)
    raises(ValueError, stream.seek, -1)
    raises(ValueError, stream.seek, 0, 3)
    raises(ValueError, stream.truncate, -1)
    raises(OverflowError, stream.seek, -(2**63) - 1)
    raises(OverflowError, stream.seek, 0, 2**31)
    raises(OverflowError, stream.read, 2**63)
    raises(OverflowError, stream.truncate, 2**63)

    last_position = 2**63 - 1
    assert stream.seek(last_position) == last_position
    raises(OverflowError, stream.seek, 1, 1)
    raises(OverflowError, stream.seek, last_position, 2)
    raises(OverflowError, stream.write, b"x")
    assert stream.read() == b"" and stream.tell() == last_position
    assert stream.write(b"") == 0 and stream.getvalue() == b"ab"


def test_lifecycle_and_inheritance():
    stream = io.BytesIO.__new__(io.BytesIO)
    assert stream.tell() == 0 and stream.getvalue() == b""
    assert isinstance(stream, io.BufferedIOBase) and isinstance(stream, io.IOBase)
    assert not isinstance(stream, io.RawIOBase)
    assert not stream.closed and not stream.isatty()
    assert stream.readable() and stream.writable() and stream.seekable()
    assert stream.flush() is None
    raises(AttributeError, setattr, stream, "closed", True)
    raises(io.UnsupportedOperation, stream.fileno)
    raises(io.UnsupportedOperation, stream.detach)

    stream.__init__(b"ab\ncd\ne")
    with stream as entered:
        assert entered is stream
        assert stream.readline() == b"ab\n"
        assert next(stream) == b"cd\n"
        target = bytearray(b"???")
        assert stream.readinto1(target) == 1 and target == b"e??"
        stream.seek(0)
        assert stream.readinto(target) == 3 and target == b"ab\n"
    assert stream.closed and stream.close() is None
    for method in (stream.tell, stream.read, stream.getvalue, stream.flush,
                   stream.readable, stream.writable, stream.seekable,
                   stream.isatty, stream.__enter__):
        raises(ValueError, method)
    raises(TypeError, stream.write, "a")
    raises(ValueError, stream.write, b"")
    raises(TypeError, stream.read, object())
    raises(ValueError, stream.truncate, object())

    stream.__init__(None)
    assert stream.closed
    raises(ValueError, stream.__init__, bytearray(b"x"))
    stream.__init__(b"reopened")
    assert not stream.closed and stream.tell() == 0
    assert stream.getvalue() == b"reopened"
    raises(TypeError, stream.__init__, "invalid")
    assert stream.tell() == 0 and stream.getvalue() == b""


def test_index_reentry():
    for name in ("read", "seek", "truncate"):
        stream = io.BytesIO(b"abc")
        index = ClosingIndex(stream)
        raises(ValueError, getattr(stream, name), index)
        assert index.calls == 1 and stream.closed

    index = ClosingIndex(stream)
    raises(ValueError, stream.truncate, index)
    assert index.calls == 0
    raises(ValueError, stream.read, index)
    assert index.calls == 1


def test_vm_storage_limit():
    # The signed stream-position limit applies even to sparse content.
    size_limit = 2**63 - 1
    stream = io.BytesIO()
    stream.seek(size_limit - 1)
    assert stream.write(b"x") == 1
    raises(OverflowError, stream.write, b"y")
    assert stream.tell() == size_limit
    assert stream.seek(-2, 2) == size_limit - 2
    assert stream.read(2) == b"\0x"
    assert stream.seek(1) == 1
    raises(OverflowError, stream.getvalue)
    raises(OverflowError, stream.read)
    assert stream.tell() == 1
    assert stream.seek(-1, 2) == size_limit - 1
    assert stream.read() == b"x"
    assert stream.truncate(0) == 0
    assert stream.getvalue() == b"" and stream.tell() == size_limit


test_sparse_writes_and_snapshots()
test_positions_and_calls()
test_lifecycle_and_inheritance()
test_index_reentry()
if sys.implementation.name == "clovervm":
    test_vm_storage_limit()
