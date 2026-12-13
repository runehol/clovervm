# Shared stream-lexer regressions checked against CPython 3.14.10.
import io
import os
import sys
from shlex import shlex, split


class Reader:
    def __init__(self, text):
        self.data = io.StringIO(text)
        self.calls = []
        self.fail = 0
        self.error = OSError("interrupted")

    def record(self, call):
        self.calls.append(call)
        if len(self.calls) == self.fail:
            raise self.error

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


class ReplacingReader(Reader):
    def read(self, size):
        if len(self.calls) == self.replace_after:
            self.lexer.instream = self.replacement
        self.record(size)
        return self.data.read(size)


def check_live_stream_callbacks():
    class WhitespaceReader(Reader):
        def read(self, size):
            self.record(size)
            if len(self.calls) == 1:
                self.lexer.whitespace += ","
            return self.data.read(size)

    reader = WhitespaceReader(",x")
    lex = shlex(reader, posix=True)
    reader.lexer = lex
    lex.whitespace_split = True
    assert lex.get_token() == "x"
    assert lex.get_token() is None

    reader = ReplacingReader("a")
    lex = shlex(reader, posix=True)
    reader.lexer = lex
    lex.whitespace_split = True
    reader.replacement = io.StringIO("b ")
    reader.replace_after = 0
    assert lex.get_token() == "ab"
    assert lex.get_token() is None
    assert reader.calls == [1]

    class CommentReader(Reader):
        def read(self, size):
            self.record(size)
            ch = self.data.read(size)
            if ch == "#":
                self.lexer.instream = self.comment
            return ch

        def readline(self):
            self.record("line")
            tail = self.data.readline()
            self.lexer.instream = self.replacement
            self.lexer.posix = False
            self.lexer.whitespace += ","
            return tail

    reader = CommentReader("a#old")
    comment = CommentReader("discard\n")
    replacement = io.StringIO("b,c ")
    lex = shlex(reader, posix=True)
    lex.whitespace_split = True
    reader.lexer = lex
    reader.comment = comment
    comment.lexer = lex
    comment.replacement = replacement
    assert lex.get_token() == "ab"
    assert lex.lineno == 2
    assert reader.calls == [1, 1]
    assert comment.calls == ["line"]
    assert replacement.tell() == 2
    assert lex.get_token() == "c"
    assert lex.get_token() == ""
    assert not reader.data.closed
    assert not comment.data.closed
    assert not replacement.closed


check_live_stream_callbacks()


def check_mode_change_at_eof():
    class ModeChangingReader(Reader):
        def read(self, size):
            self.record(size)
            if len(self.calls) == 1:
                self.lexer.posix = not self.lexer.posix
            return self.data.read(size)

    stop = object()
    for initial_posix in (False, True):
        reader = ModeChangingReader("a ")
        lex = shlex(reader, posix=initial_posix)
        reader.lexer = lex
        assert next(lex) == "a"
        if sys.implementation.name == "clovervm":
            assert next(lex, stop) is stop
            assert reader.calls == [1, 1, 1]
        assert lex.get_token() == ("" if initial_posix else None)
        if sys.implementation.name == "clovervm" and initial_posix:
            lex.push_token("")
            assert next(lex, stop) == ""
            assert reader.calls == [1, 1, 1, 1]

    if sys.implementation.name == "clovervm":
        # A final quoted empty word is a token even when the scan reads EOF.
        reader = ModeChangingReader("''")
        lex = shlex(reader, posix=False)
        reader.lexer = lex
        assert next(lex, stop) == ""
        assert reader.calls == [1, 1, 1]
        assert next(lex, stop) is stop


check_mode_change_at_eof()


def check_overridden_get_token():
    class FooterLexer(shlex):
        footer_pending = True

        def get_token(self):
            token = shlex.get_token(self)
            if token is None and self.footer_pending:
                self.footer_pending = False
                return "footer"
            return token

    class StopLexer(shlex):
        def get_token(self):
            token = shlex.get_token(self)
            return self.eof if token == "stop" else token

    assert list(FooterLexer(io.StringIO("a"), posix=True)) == ["a", "footer"]
    assert list(StopLexer(io.StringIO("a stop b"), posix=True)) == ["a"]


check_overridden_get_token()


def check_pushed_token_equality():
    class PushedToken(str):
        def __eq__(self, other):
            assert self.lexer.get_token() is None
            return False

    lex = shlex(io.StringIO(""), posix=True)
    token = PushedToken("pushed")
    token.lexer = lex
    lex.push_token(token)
    assert next(lex, None) is token


check_pushed_token_equality()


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


def check_retry_after_rebinding():
    reader = ReplacingReader("a")
    lex = shlex(reader, posix=True)
    reader.lexer = lex
    reader.replacement = io.StringIO("b ")
    reader.replace_after = 1
    reader.fail = 2
    try:
        lex.get_token()
        assert False
    except OSError as error:
        assert error is reader.error
    assert reader.replacement.tell() == 0
    assert lex.get_token() == "ab"
    assert lex.get_token() is None
    assert reader.calls == [1, 1]


check_retry_after_rebinding()


class RetiringReader(Reader):
    def read(self, size):
        self.record(size)
        if len(self.calls) == self.retire_at:
            setattr(self.lexer, self.setting, "")
        elif len(self.calls) == self.retire_at + 1:
            setattr(self.lexer, self.setting, self.marker)
        return self.data.read(size)


def check_removed_syntax_marker():
    reader = RetiringReader("'axb' ")
    lex = shlex(reader, posix=True)
    reader.lexer = lex
    reader.retire_at = 3
    reader.setting = "quotes"
    reader.marker = "'"
    assert lex.get_token() == "ab"
    assert lex.get_token() is None

    # CPython would read again if the active marker disappears at EOF.
    if sys.implementation.name == "clovervm":
        for case in (("'", "quotes"), ("\\", "escape")):
            reader = RetiringReader(case[0])
            lex = shlex(reader, posix=True)
            reader.lexer = lex
            reader.retire_at = 2
            reader.setting = case[1]
            reader.marker = case[0]
            reader.fail = 3
            assert lex.get_token() is None
            assert reader.calls == [1, 1]


check_removed_syntax_marker()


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


def split_outcome(value, comments, posix):
    try:
        return split(value, comments=comments, posix=posix)
    except ValueError as error:
        return str(error)


# The stream and string paths produce the same tokens and syntax errors
# when the stream delivers the same text.
for mode in (False, True):
    for comments in (False, True):
        for source in ("", " \t\r\n", "caf\u00e9 \U0001f600 ;|&",
                       "a#ignored\nb '#' #end", "a#ignored\rb",
                       "'a'b", "a'b c'd", "''\"\"", r"foo\ bar",
                       r'"a\$b\"c\\d"', "\\#x", "a\\\nb", "'", 'a"unfinished', "a\\"):
            with io.StringIO("!" + source) as stream:
                stream.seek(1)
                assert split_outcome(stream, comments, mode) == split_outcome(source, comments, mode)
                assert stream.tell() == 1 + len(source)
                assert not stream.closed
                assert split(s=stream, comments=comments, posix=mode) == []

    for fail in (2, 3):
        reader = Reader("a#tail\nb")
        reader.fail = fail
        try:
            split(reader, comments=True, posix=mode)
            assert False
        except OSError as error:
            assert error is reader.error
        assert reader.calls == ([1, 1] if fail == 2 else [1, 1, "line"])
        assert not reader.data.closed
        assert reader.data.read() == ("#tail\nb" if fail == 2 else "tail\nb")

    reader = Reader("a#tail\nb")
    assert split(reader, posix=mode) == ["a#tail", "b"]
    assert "line" not in reader.calls
    assert not reader.data.closed

try:
    split(MissingReadline(), comments=True)
    assert False
except AttributeError:
    pass


with io.FileIO(path, "x") as raw:
    raw.write(b"!a#ignored\rb 'c d'")
try:
    for mode in (False, True):
        with io.TextIOWrapper(io.BufferedReader(io.FileIO(path), 2)) as stream:
            assert stream.read(1) == "!"
            expected = ["a", "b", "c d"] if mode else ["ab", "'c d'"]
            assert split(stream, comments=True, posix=mode) == expected
            assert split(stream, posix=mode) == []
            assert not stream.closed
    try:
        split(stream)
        assert False
    except ValueError:
        pass

    with io.FileIO(path, "w") as raw:
        raw.write(b"first \xff")
    with io.TextIOWrapper(io.BufferedReader(io.FileIO(path), 2)) as stream:
        try:
            split(stream)
            assert False
        except UnicodeDecodeError:
            pass
        assert not stream.closed
finally:
    os.unlink(path)
