import errno
import os
from errno import EIO, EINTR
from io import StringIO, TextIOBase, TextIOWrapper, UnsupportedOperation


def expect(error_type, operation, *args):
    try:
        operation(*args)
    except error_type as error:
        return error
    raise AssertionError("expected " + error_type.__name__)


for stream_type in (StringIO, TextIOWrapper):
    assert stream_type.readlines is TextIOBase.readlines
    assert stream_type.writelines is TextIOBase.writelines


class Hint:
    def __index__(self):
        return 2


class WriteProbe(StringIO):
    @property
    def write(self):
        self.events.append("lookup")
        return self.write_line

    def write_line(self, line):
        self.events.append(line)
        if line == "retry" and self.events.count("retry") == 1:
            raise InterruptedError(EINTR, "interrupted")
        if line == "fail":
            if self.events.count("fail") != 1:
                raise AssertionError("retried a permanent write error")
            raise self.failure
        StringIO.write(self, line)
        return 0


class ReadProbe(TextIOBase):
    @property
    def closed(self):
        raise AssertionError("custom iterator owns the closed check")

    def __iter__(self):
        self.events.append("iter")
        return iter([self.line, "tail"])


class SizedLine(str):
    def __len__(self):
        return 5


class TracedHint:
    def __index__(self):
        reader.events.append("hint")
        return 4


reader = ReadProbe()
reader.events = []
reader.line = SizedLine("x")
assert reader.readlines(TracedHint()) == ["x"]
assert reader.events == ["hint", "iter"]
reader.line = object()
assert reader.readlines(None) == [reader.line, "tail"]
expect(TypeError, reader.readlines, 1)
reader.events = []
expect(TypeError, TextIOBase.readlines, ["line"], TracedHint())
assert reader.events == []


class BrokenSource:
    def __init__(self, events):
        self.events = events
        self.first = True

    def __iter__(self):
        self.events.append("source started")
        return self

    def __next__(self):
        if self.first:
            self.first = False
            return "prefix"
        self.events.append("source failed")
        raise RuntimeError("iterator failed")


with WriteProbe() as writer:
    writer.events = []
    writer.failure = OSError(EIO, "write failed")
    assert writer.writelines([]) is None
    assert writer.events == []
    assert writer.writelines(["retry"]) is None
    assert writer.events == ["lookup", "retry", "lookup", "retry"]
    assert writer.getvalue() == "retry"
    writer.events = []
    expect(RuntimeError, writer.writelines, BrokenSource(writer.events))
    assert writer.events == ["source started", "lookup", "prefix", "source failed"]
    assert writer.getvalue() == "retryprefix"
    writer.events = []
    errno.EINTR = EIO
    try:
        error = expect(OSError, writer.writelines, ["more", "fail", "unreached"])
    finally:
        errno.EINTR = EINTR
    assert error is writer.failure
    assert writer.events == ["lookup", "more", "lookup", "fail"]
    assert writer.getvalue() == "retryprefixmore"


expect(ValueError, writer.writelines, BrokenSource(writer.events))
assert writer.events == ["lookup", "more", "lookup", "fail"]
expect(ValueError, writer.writelines, [])

base = TextIOBase()
assert base.writelines(()) is None
expect(UnsupportedOperation, base.writelines, ["x"])
expect(UnsupportedOperation, base.readlines)
base.close()
expect(ValueError, base.readlines)
expect(ValueError, base.readlines, 1)
expect(TypeError, base.readlines, 2.0)

stream = StringIO()
expect(TypeError, lambda: stream.readlines(hint=1))
expect(TypeError, lambda: stream.writelines(lines=[]))
expect(TypeError, stream.writelines, None)
assert stream.writelines("ab") is None
expect(TypeError, stream.writelines, ["c", b"invalid", "unreached"])
assert stream.getvalue() == "abc"
stream.close()


def check_reads(stream):
    with stream:
        expect(OverflowError, stream.readlines, 1 << 63)
        expect(OverflowError, stream.readlines, -(1 << 63) - 1)
        assert stream.readlines(Hint()) == ["\u00e9\n", "b\n"]
        assert stream.readline() == "c\n"
        assert stream.readlines() == ["tail"]
        assert stream.readlines(1) == []
    expect(ValueError, stream.readlines)
    expect(ValueError, stream.readlines, 1)
    expect(ValueError, stream.writelines, [])


data = "\u00e9\nb\nc\ntail"
for hint in (None, 0, -1, -(1 << 63), (1 << 63) - 1):
    assert StringIO(data).readlines(hint) == ["\u00e9\n", "b\n", "c\n", "tail"]
check_reads(StringIO(data))

path = "clover-io-bulk-text-lines-" + str(os.getpid())
try:
    with open(path, "w", encoding="utf-8", newline="\r\n") as stream:
        expect(UnsupportedOperation, stream.readlines, 1)
        assert stream.writelines(["\u00e9\n", "b\n", "c"]) is None
        expect(TypeError, stream.writelines, ["\ntail", 42, "unreached"])
    with open(path, "rb") as stream:
        assert stream.read() == b"\xc3\xa9\r\nb\r\nc\r\ntail"
    check_reads(open(path, encoding="utf-8"))
    with open(path, encoding="utf-8") as stream:
        assert stream.writelines([]) is None
        expect(UnsupportedOperation, stream.writelines, ["x"])
finally:
    os.unlink(path)
