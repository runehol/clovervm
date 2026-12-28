import io
import json
import os


class RecordingReader:
    def __init__(self, events, text):
        self.events = events
        self.text = text

    @property
    def read(self):
        self.events.append("lookup")
        return self.read_text

    def read_text(self, *args, **kwargs):
        self.events.append(("read", args, kwargs))
        return self.text


class FailingReader:
    def __init__(self, error):
        self.error = error

    def read(self):
        raise self.error


def test_reader_and_hooks():
    events = []
    reader = RecordingReader(events, '{"count":-0,"amount":1.25e+2}')

    def parse_int(token):
        events.append(("int", token))
        return token

    def parse_float(token):
        events.append(("float", token))
        return token

    def object_hook(obj):
        events.append("object")
        return [obj]

    assert json.load(fp=reader, object_hook=object_hook, parse_int=parse_int,
                     parse_float=parse_float) == [{"count": "-0", "amount": "1.25e+2"}]
    assert events == ["lookup", ("read", (), {}), ("int", "-0"),
                      ("float", "1.25e+2"), "object"]

    events.clear()
    try:
        json.load(reader, object_hook)
    except TypeError:
        assert events == []
    else:
        assert False

    failure = OSError("read failed")
    try:
        json.load(FailingReader(failure), parse_int=parse_int)
    except OSError as error:
        assert error is failure
        assert events == []
    else:
        assert False


def check_decode_error(stream, text, pos, line, column):
    try:
        json.load(stream)
    except json.JSONDecodeError as error:
        assert (error.doc, error.pos, error.lineno, error.colno) == (
            text, pos, line, column
        )
    else:
        assert False


def test_pairs_and_constant_read_timing():
    events = []

    class FalsyConstant:
        def __init__(self, events):
            self.events = events

        def __bool__(self):
            self.events.append("constant setup")
            return False

    def pairs_hook(pairs):
        events.append("pairs")
        return pairs

    reader = RecordingReader(events, '{"z":Infinity,"a":{},"z":2}')
    assert json.load(reader, parse_constant=FalsyConstant(events),
                     object_pairs_hook=pairs_hook) == [
        ("z", float("inf")), ("a", []), ("z", 2)
    ]
    assert events == ["lookup", ("read", (), {}), "constant setup", "pairs", "pairs"]
    events.clear()

    failure = KeyError("constant")

    def fail(token):
        events.append(token)
        raise failure

    reader = RecordingReader(events, '{"z":-Infinity}')
    try:
        json.load(reader, parse_constant=fail, object_pairs_hook=pairs_hook)
    except KeyError as error:
        assert error is failure
        assert events == ["lookup", ("read", (), {}), "-Infinity"]
    else:
        assert False


def test_text_streams():
    text = '{"city":"Z\u00fcrich","scores":[1,2]}\n'
    expected = {"city": "Z\u00fcrich", "scores": [1, 2]}
    with io.StringIO("skip" + text) as stream:
        assert stream.read(4) == "skip"
        assert json.load(stream) == expected
        check_decode_error(stream, "", 0, 1, 1)

    malformed = "[1,\n!"
    with io.StringIO(malformed) as stream:
        check_decode_error(stream, malformed, 4, 2, 1)
        assert stream.read() == ""

    path = "clover-json-load-" + str(os.getpid())
    raw = io.FileIO(path, "x")
    try:
        with raw:
            raw.write(text.encode("utf-8"))
        with io.TextIOWrapper(io.BufferedReader(io.FileIO(path), 2),
                              encoding="utf-8") as stream:
            assert json.load(stream) == expected
            assert stream.read() == ""
    finally:
        os.unlink(path)


test_reader_and_hooks()
test_pairs_and_constant_read_timing()
test_text_streams()
