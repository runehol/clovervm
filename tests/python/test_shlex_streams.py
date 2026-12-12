# Shared stream-lexer regressions checked against CPython 3.14.10.
import io
import os
from shlex import shlex


class Reader:
    def __init__(self, text):
        self.data = io.StringIO(text)
        self.calls = []
        self.fail = 0

    def record(self, call):
        self.calls.append(call)
        if len(self.calls) == self.fail:
            raise OSError("interrupted")

    def read(self, size):
        self.record(size)
        return self.data.read(size)

    def readline(self):
        self.record("line")
        return self.data.readline()


reader = Reader("a&&b#end")
lex = shlex(instream=reader, posix=True, punctuation_chars=True)
assert lex.instream is reader
assert reader.calls == []
lex.push_token("first")
assert next(lex) == "first"
assert reader.calls == []
assert next(lex) == "a"
assert reader.calls == [1, 1]
assert next(lex) == "&&"
assert reader.calls == [1, 1, 1, 1]
assert next(lex) == "b"
assert reader.calls == [1, 1, 1, 1, 1, "line"]
assert lex.lineno == 2
assert lex.get_token() is None
assert lex.get_token() is None
assert reader.calls == [1, 1, 1, 1, 1, "line", 1, 1]

with io.StringIO("!a b") as stream:
    stream.seek(1)
    lex = shlex(stream)
    assert stream.tell() == 1
    assert next(lex) == "a"
    assert stream.tell() == 3
    assert next(lex) == "b"
    stream.seek(0)
    assert lex.get_token() == ""
    assert stream.tell() == 1
    assert lex.get_token() == ""
# Even terminal EOF observes a subsequent close.
try:
    lex.get_token()
    assert False
except ValueError:
    pass

for invalid in (1, [], b"text"):
    lex = shlex(invalid)
    try:
        lex.get_token()
        assert False
    except AttributeError:
        pass

class BinaryReader:
    def read(self, size):
        return b"x"


lex = shlex(BinaryReader())
try:
    next(lex)
    assert False
except TypeError:
    pass


class MissingReadline:
    def read(self, size):
        return "#"


lex = shlex(MissingReadline())
try:
    next(lex)
    assert False
except AttributeError:
    pass
assert lex.lineno == 1


# A failed readline leaves the tail unread. After a failed escape read,
# CPython resumes in escape state with a fresh per-pull return state.
for case in (("abc", 2, "abc"), ("'a b'", 3, "a b"),
             ("a#bc", 3, "abc"), ("\\ a", 2, "a")):
    reader = Reader(case[0])
    reader.fail = case[1]
    lex = shlex(reader, posix=True)
    try:
        next(lex)
        assert False
    except OSError as error:
        assert str(error) == "interrupted"
    assert lex.lineno == 1
    assert next(lex) == case[2]

for case in (("'", "No closing quotation"), ("\\", "No escaped character")):
    reader = Reader("x " + case[0])
    lex = shlex(reader, posix=True)
    assert next(lex) == "x"
    for attempt in range(2):
        try:
            next(lex)
            assert False
        except ValueError as error:
            assert str(error) == case[1]
    assert reader.calls == [1, 1, 1, 1, 1]


def check_comments(stream, posix):
    lex = shlex(stream, posix=posix)
    assert next(lex) == ("caf\u00e9" if posix else "caf")
    if not posix:
        assert next(lex) == "\u00e9"
    assert next(lex) == ("a" if posix else "ab")
    assert lex.lineno == 2
    if posix:
        assert next(lex) == "b"
    assert list(lex) == (["#"] if posix else ["'#'"])
    assert lex.lineno == 3
    assert not stream.closed


path = "clover-shlex-stream-" + str(os.getpid())
source = "caf\u00e9 a#ignored\r\nb '#' #end"
raw = io.FileIO(path, "x")
try:
    with raw:
        raw.write(source.encode("utf-8"))
    for mode in (False, True):
        with io.TextIOWrapper(io.BufferedReader(io.FileIO(path), 2)) as stream:
            check_comments(stream, mode)
        with io.StringIO(source) as stream:
            check_comments(stream, mode)
finally:
    os.unlink(path)
