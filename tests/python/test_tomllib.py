import io
import os
import struct
import tomllib


def expect_error(kind, call, *args, **kwargs):
    try:
        call(*args, **kwargs)
    except kind as error:
        return error
    assert False, "expected an exception"


def test_project():
    project = tomllib.loads(
        '[project]\nname = "paint"\nversion = "1.0"\n' +
        'dependencies = [ # runtime\n "p>=1", "q; sys_platform == \'darwin\'",\n]\n' +
        'authors = [{name = "Ada", contact.email = "ada@example.org"}]\n' +
        'readme = """\r\nA \\u2728 place\\\r\n   to start."""\n' +
        "license = '''\nA \\literal\ntext'''\n" +
        '[tool.demo.options]\nflag = true\n' +
        '[tool.demo]\n"escaped\\u002ekey".color = "blue"\n' +
        '[[tool.demo.targets]]\nname = "one"\n' +
        '[tool.demo.targets.options]\noptimize = false\n' +
        '[[tool.demo.targets]]\nname = "two"\n' +
        '[tool.demo.targets.options]\noptimize = true\n'
    )
    assert project["project"] == {
        "name": "paint",
        "version": "1.0",
        "dependencies": ["p>=1", "q; sys_platform == 'darwin'"],
        "authors": [{"name": "Ada", "contact": {"email": "ada@example.org"}}],
        "readme": "A \u2728 placeto start.",
        "license": "A \\literal\ntext",
    }
    assert project["tool"]["demo"] == {
        "options": {"flag": True},
        "escaped.key": {"color": "blue"},
        "targets": [
            {"name": "one", "options": {"optimize": False}},
            {"name": "two", "options": {"optimize": True}},
        ],
    }
    assert tomllib.loads('a.b=1\na.c=2\n""=3\n1979-05-27 = "date-like key"') == {
        "a": {"b": 1, "c": 2}, "": 3, "1979-05-27": "date-like key",
    }


def test_errors():
    for text in [
        'a=1\n"a"=2',
        "a.b=1\n[a]",
        "[a]\n[a]",
        "[a.b]\n[a]\nb.c=1",
        "a=[]\n[[a]]",
        "a={x=1}\na.y=2",
        "a.b=1\na=2",
        "[a]\n[[a]]",
        "a={x.y=1, x.y=2}",
        "a={b={}, b.c=2}",
        "a={b=1,}",
        "a={\nb=1}",
        'a="\\uD800"',
        'a="\\U00110000"',
        'a="\\e"',
        "a=0x_1",
        "a=-0x1",
        "a=01",
        "a=1__2",
        "a=1.",
        "a=1e+",
        "a=1\rb=2",
        "# control\x7f",
        "\ufeffa=1",
    ]:
        expect_error(tomllib.TOMLDecodeError, tomllib.loads, text)

    normalized = 'x="\u00e9\U0001f600"\nx=2'
    error = expect_error(tomllib.TOMLDecodeError, tomllib.loads,
                         normalized.replace("\n", "\r\n"))
    assert isinstance(error, ValueError)
    assert (error.doc, error.pos, error.lineno, error.colno) == (normalized, 10, 2, 4)
    assert error.msg == "Cannot overwrite a value"
    assert str(error) == "Cannot overwrite a value (at end of document)"

    error = expect_error(tomllib.TOMLDecodeError, tomllib.loads, "x = [1,")
    assert (error.pos, error.lineno, error.colno) == (7, 1, 8)
    error = tomllib.TOMLDecodeError("bad", "a\nb", 2)
    assert str(error) == "bad (at line 2, column 1)"


class FloatHook:
    def __init__(self):
        self.tokens = []

    def __call__(self, token):
        self.tokens.append(token)
        assert tomllib.loads("nested = true") == {"nested": True}
        return ("float", token)


def test_numbers_and_callbacks():
    assert tomllib.loads("i=[0xDEAD_beef, 0o755, 0b10_10, +1_000, -0]")["i"] == [
        3735928559, 493, 10, 1000, 0
    ]
    assert tomllib.loads("i=[0xFFFF_FFFF_FFFF_FFFF, -9_223_372_036_854_775_808]")["i"] == [
        18446744073709551615, -9223372036854775808
    ]
    floats = tomllib.loads("f=[-0.0, +inf, -inf, -nan, 1e1000, -1e-1000]")["f"]
    assert floats[0].hex() == "-0x0.0p+0"
    assert floats[1] == float("inf")
    assert floats[2] == float("-inf")
    assert struct.pack(">d", floats[3]).hex() == "fff8000000000000"
    assert floats[4] == float("inf")
    assert floats[5].hex() == "-0x0.0p+0"

    hook = FloatHook()
    parsed = tomllib.loads("x = [2, 1_2.3E-4, { n = -nan }, +inf]", parse_float=hook)
    assert hook.tokens == ["1_2.3E-4", "-nan", "+inf"]
    assert parsed["x"] == [2, ("float", "1_2.3E-4"), {"n": ("float", "-nan")},
                           ("float", "+inf")]
    expect_error(tomllib.TOMLDecodeError, tomllib.loads, "x=1.2__3", parse_float=hook)
    assert hook.tokens[-1] == "1.2"
    assert tomllib.loads("x=1", parse_float=None) == {"x": 1}
    expect_error(TypeError, tomllib.loads, "x=1.0", parse_float=None)

    class ListResult(list):
        pass

    class DictResult(dict):
        pass

    for bad in ([], {}, ListResult(), DictResult()):
        def invalid_result(token):
            return bad

        error = expect_error(ValueError, tomllib.loads, "x=1.0",
                             parse_float=invalid_result)
        assert str(error) == "parse_float must not return dicts or lists"

    failure = OSError("callback failed")

    def failing_hook(token):
        raise failure

    assert expect_error(OSError, tomllib.loads, "x=1e4", parse_float=failing_hook) is failure


def test_dates():
    hook = FloatHook()
    for token in (
        "1979-05-27",
        "07:32:00.12345",
        "1979-05-27T07:32:00",
        "1979-05-27t07:32:00z",
        "1979-05-27 07:32:00.5-08:00",
    ):
        error = expect_error(tomllib.TOMLDecodeError, tomllib.loads,
                             "x = [{v = " + token + "}]", parse_float=hook)
        assert error.pos == 10
        assert error.msg == "Date and time literals are not supported"
    assert hook.tokens == []
    assert tomllib.loads('x = "1979-05-27 07:32:00"') == {"x": "1979-05-27 07:32:00"}


class Reader:
    def __init__(self, data):
        self.data = data
        self.events = []

    @property
    def read(self):
        self.events.append("lookup")
        return self.read_data

    def read_data(self, *args, **kwargs):
        self.events.append((args, kwargs))
        return self.data


class BrokenReader:
    def __init__(self, failure):
        self.failure = failure

    def read(self):
        raise self.failure


def test_streams():
    reader = Reader(b'x="Z\xc3\xbcrich"\r\ny=1.5\r\n')
    hook = FloatHook()
    assert tomllib.load(reader, parse_float=hook) == {"x": "Z\u00fcrich", "y": ("float", "1.5")}
    assert reader.events == ["lookup", ((), {})]
    assert hook.tokens == ["1.5"]

    expect_error(TypeError, tomllib.load, reader, float)
    expect_error(TypeError, tomllib.load, fp=reader)
    assert reader.events == ["lookup", ((), {})]
    expect_error(TypeError, tomllib.loads, s="x=1")
    expect_error(TypeError, tomllib.loads, b"x=1")
    expect_error(TypeError, tomllib.load, io.StringIO("x=1"))
    assert tomllib.load(Reader(bytearray(b"x=1"))) == {"x": 1}

    failure = AttributeError("read failed")

    assert expect_error(AttributeError, tomllib.load, BrokenReader(failure)) is failure
    error = expect_error(UnicodeDecodeError, tomllib.load, Reader(b'x="\xff"'))
    assert (error.encoding, error.start, error.end) == ("utf-8", 3, 4)
    error = expect_error(tomllib.TOMLDecodeError, tomllib.load, Reader(b"\xef\xbb\xbfx=1"))
    assert error.pos == 0

    path = "clover-tomllib-load-" + str(os.getpid())
    raw = io.FileIO(path, "x")
    try:
        with raw:
            raw.write(b'skipx="Z\xc3\xbcrich"\r\n')
        with io.BufferedReader(io.FileIO(path), 2) as stream:
            assert stream.read(4) == b"skip"
            assert tomllib.load(stream) == {"x": "Z\u00fcrich"}
            assert not stream.closed
            assert tomllib.load(stream) == {}
    finally:
        os.unlink(path)


test_project()
test_errors()
test_numbers_and_callbacks()
test_dates()
test_streams()
