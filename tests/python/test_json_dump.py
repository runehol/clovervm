import io
import json
import os


class Payload:
    pass


class RecordingWriter:
    def __init__(self, events, on_write=None):
        self.events = events
        self.on_write = on_write

    @property
    def write(self):
        self.events.append("lookup")
        return self.record

    def record(self, text):
        assert isinstance(text, str)
        self.events.append(text)
        if self.on_write is not None:
            self.on_write(text)
        return 0


def chunks(events):
    result = []
    for i in range(0, len(events), 2):
        assert events[i] == "lookup"
        result.append(events[i + 1])
    return result


def test_chunks():
    events = []
    writer = RecordingWriter(events)
    assert json.dump(obj=[1, {"a": "\u00e9", "b": (2, False)}, [], {}],
                     fp=writer) is None
    assert chunks(events) == [
        "[1", ", ", "{", '"a"', ": ", '"\\u00e9"', ", ", '"b"', ": ",
        "[2", ", false", "]", "}", ", ", "[]", ", ", "{}", "]",
    ]
    events.clear()
    assert json.dump("line\n", writer) is None
    assert chunks(events) == ['"line\\n"']
    events.clear()
    try:
        json.dump(1, writer, False)
    except TypeError:
        assert events == []
    else:
        assert False
    for separators in ((",",), (",", ":", ";")):
        try:
            json.dump(1, writer, separators=separators)
        except ValueError as error:
            assert getattr(error, "__context__", None) is None
            assert events == []
        else:
            assert False
        try:
            json.dumps(1, separators=separators)
        except ValueError as error:
            assert getattr(error, "__context__", None) is None
        else:
            assert False


def test_failures_and_callbacks():
    events = []
    value = Payload()
    write_error = OSError("write failed")
    encode_error = ValueError("conversion failed")

    def reject_separator(text):
        if text == ", ":
            raise write_error

    def fail(obj):
        assert obj is value
        events.append("default")
        raise encode_error

    try:
        json.dump([1, value], RecordingWriter(events, reject_separator), default=fail)
    except OSError as error:
        assert error is write_error
        assert chunks(events) == ["[1", ", "]
    else:
        assert False

    with io.StringIO() as stream:
        events.clear()
        try:
            json.dump({"a": [1, value]}, stream, default=fail)
        except ValueError as error:
            assert error is encode_error
            assert events == ["default"]
            assert stream.getvalue() == '{"a": [1, '
        else:
            assert False
        assert not stream.closed

    writer = RecordingWriter(events)
    events.clear()
    try:
        json.dump([1, float("nan")], writer, allow_nan=False)
    except ValueError:
        assert chunks(events) == ["[1"]
    else:
        assert False
    events.clear()
    try:
        json.dump({"a": 1, (2,): 3}, writer)
    except TypeError:
        assert chunks(events) == ["{", '"a"', ": ", "1"]
    else:
        assert False
    cycle = []
    cycle.append(cycle)
    events.clear()
    try:
        json.dump(cycle, writer)
    except ValueError:
        assert chunks(events) == ["["]
    else:
        assert False
    cycle.clear()

    def convert(obj):
        assert obj is value
        events.append("default")
        return 8

    events.clear()
    json.dump([value, 2], writer, default=convert)
    assert events == ["lookup", "[", "default", "lookup", "8", "lookup",
                      ", 2", "lookup", "]"]


def test_stop_iteration():
    events = []
    failure = StopIteration("stop")

    def stop(value):
        raise failure

    try:
        json.dump([Payload()], RecordingWriter(events), default=stop)
    except RuntimeError as error:
        assert str(error) == "generator raised StopIteration"
        assert chunks(events) == ["["]
    else:
        assert False
    events.clear()
    try:
        json.dump([Payload()], RecordingWriter(events, stop), default=stop)
    except StopIteration as error:
        assert error is failure
        assert chunks(events) == ["["]
    else:
        assert False


def test_live_iteration():
    events = []
    sequence = [1]

    def extend_sequence(text):
        if text == "[1":
            sequence.append(2)
            with io.StringIO() as stream:
                json.dump(["nested"], stream)
                assert stream.getvalue() == '["nested"]'

    json.dump(sequence, RecordingWriter(events, extend_sequence))
    assert chunks(events) == ["[1", ", 2", "]"]

    source = {"a": 1, "b": 2}

    def replace(text):
        if text == "1":
            source["b"] = 3

    writer = RecordingWriter(events, replace)
    events.clear()
    json.dump(source, writer)
    assert "".join(chunks(events)) == '{"a": 1, "b": 3}'
    source["b"] = 2
    events.clear()
    json.dump(source, writer, sort_keys=True)
    assert "".join(chunks(events)) == '{"a": 1, "b": 2}'

    def resize(text):
        if text == "1":
            source["c"] = 4

    events.clear()
    try:
        json.dump(source, RecordingWriter(events, resize))
    except RuntimeError:
        assert chunks(events) == ["{", '"a"', ": ", "1"]
    else:
        assert False


class Truth:
    def __init__(self, events, name, truth):
        self.events = events
        self.name = name
        self.truth = truth

    def __bool__(self):
        self.events.append(self.name)
        return self.truth


class Sequence(list):
    def __len__(self):
        self.events.append("len")
        return list.__len__(self)

    def __iter__(self):
        self.events.append("iter")
        return list.__iter__(self)


class Mapping(dict):
    def items(self):
        self.events.append("items")
        return dict.items(self)


class Row(tuple):
    def __iter__(self):
        return iter(["ok", 1])


class Rows(dict):
    def items(self):
        return [Row(("ignored",)), ["malformed"]]


def test_option_and_subclass_order():
    events = []
    sequence = Sequence(["\u00e9"])
    sequence.events = events
    mapping = Mapping({"a": 1})
    mapping.events = events
    json.dump([sequence, mapping], RecordingWriter(events),
              ensure_ascii=Truth(events, "ascii", False),
              check_circular=Truth(events, "circular", True),
              allow_nan=Truth(events, "nan", True), sort_keys=Truth(events, "sort", True))
    assert events == [
        "ascii", "circular", "ascii",
        "lookup", "[", "len", "iter", "lookup", '["\u00e9"', "lookup", "]",
        "lookup", ", ", "lookup", "{", "sort", "items", "lookup", '"a"',
        "lookup", ": ", "lookup", "1", "lookup", "}", "lookup", "]",
    ]
    events.clear()
    try:
        json.dump(Rows({"unused": 0}), RecordingWriter(events))
    except ValueError as error:
        assert getattr(error, "__context__", None) is None
        assert chunks(events) == ["{", '"ok"', ": ", "1"]
    else:
        assert False


def test_text_streams():
    value = {"z": "caf\u00e9", "a": 1}
    text = '{"a":1,"z":"caf\u00e9"}'
    with io.StringIO("prefix:") as stream:
        stream.seek(7)
        assert json.dump(value, stream, ensure_ascii=False, sort_keys=True,
                         separators=(",", ":")) is None
        assert stream.getvalue() == "prefix:" + text

    path = "clover-json-dump-" + str(os.getpid())
    raw = io.FileIO(path, "x")
    try:
        with io.TextIOWrapper(io.BufferedWriter(raw, 4), encoding="utf-8") as stream:
            assert json.dump(value, stream, ensure_ascii=False, sort_keys=True,
                             separators=(",", ":")) is None
            assert not stream.closed
            stream.write("\n")
        with io.FileIO(path) as reader:
            expected = (text + "\n").encode("utf-8")
            assert reader.read(len(expected) + 1) == expected
    finally:
        os.unlink(path)


test_chunks()
test_failures_and_callbacks()
test_stop_iteration()
test_live_iteration()
test_option_and_subclass_order()
test_text_streams()
