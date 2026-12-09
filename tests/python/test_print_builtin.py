import io
import sys

saved_stdout = sys.stdout
capture = io.StringIO()
explicit = io.StringIO()
try:
    sys.stdout = capture
    assert print(1, True, None, "ok") is None
    assert print(1.5, 1.0, 1e20, file=None) is None
    assert print() is None
    assert print(1, 2, 3, sep=", ", end="!") is None
    assert print(1, 2, sep=None, end=None) is None
    assert print("explicit", file=explicit, flush=True) is None
finally:
    sys.stdout = saved_stdout
assert capture.getvalue() == "1 True None ok\n1.5 1.0 1e+20\n\n1, 2, 3!1 2\n"
assert explicit.getvalue() == "explicit\n"


events = []


class Recorder:
    def __init__(self, label):
        self.label = label

    @property
    def write(self):
        events.append((self.label, "lookup write"))
        return self.record_write

    def record_write(self, text):
        events.append((self.label, "write", text))
        return "ignored"

    @property
    def flush(self):
        events.append((self.label, "lookup flush"))
        return self.record_flush

    def record_flush(self):
        events.append((self.label, "flush"))
        return "ignored"


class SelectStream:
    def __bool__(self):
        events.append("truth")
        sys.stdout = selected
        return True


class ReassignStdout:
    def __str__(self):
        events.append("convert value")
        sys.stdout = replacement
        return "1"


class MarkedText(str):
    def __str__(self):
        events.append("convert " + str.__str__(self))
        return str.__str__(self)


selected = Recorder("selected")
replacement = Recorder("replacement")
try:
    sys.stdout = replacement
    assert print(
        ReassignStdout(), 2, sep=MarkedText(", "), end=MarkedText("!"),
        flush=SelectStream()
    ) is None
    assert sys.stdout is replacement
    print("next")
finally:
    sys.stdout = saved_stdout
assert events == [
    "truth",
    ("selected", "lookup write"), "convert value", ("selected", "write", "1"),
    ("selected", "lookup write"), "convert , ", ("selected", "write", ", "),
    ("selected", "lookup write"), ("selected", "write", "2"),
    ("selected", "lookup write"), "convert !", ("selected", "write", "!"),
    ("selected", "lookup flush"), ("selected", "flush"),
    ("replacement", "lookup write"), ("replacement", "write", "next"),
    ("replacement", "lookup write"), ("replacement", "write", "\n"),
]

events.clear()
print(end="", file=selected, flush=True)
print("x", "y", sep="", end="", file=selected)
assert events == [
    ("selected", "lookup write"), ("selected", "write", ""),
    ("selected", "lookup flush"), ("selected", "flush"),
    ("selected", "lookup write"), ("selected", "write", "x"),
    ("selected", "lookup write"), ("selected", "write", ""),
    ("selected", "lookup write"), ("selected", "write", "y"),
    ("selected", "lookup write"), ("selected", "write", ""),
]

class MutableWriter:
    def write(self, text):
        events.append(("original writer", text))

    def write_replacement(self, text):
        events.append(("replacement writer", text))


class RebindWriter:
    def __str__(self):
        events.append("rebind writer")
        MutableWriter.write = MutableWriter.write_replacement
        return "1"


events.clear()
print(RebindWriter(), 2, file=MutableWriter())
assert events == [
    "rebind writer", ("original writer", "1"),
    ("replacement writer", " "), ("replacement writer", "2"),
    ("replacement writer", "\n"),
]


class BadConversion:
    def __str__(self):
        events.append("failed conversion")
        raise failure


class NonString:
    def __str__(self):
        return 42


class BadTruth:
    def __bool__(self):
        raise failure


class BadWriter(Recorder):
    def record_write(self, text):
        Recorder.record_write(self, text)
        if text == "!":
            raise failure


class BadFlush(Recorder):
    def record_flush(self):
        Recorder.record_flush(self)
        raise failure


failure = ValueError("callback failed")


def expect_error(error_type, *args, **kwargs):
    try:
        print(*args, **kwargs)
    except error_type as error:
        return error
    raise AssertionError("expected print to raise")


events.clear()
try:
    sys.stdout = None
    assert print(BadConversion(), sep=1, end=2, flush=True) is None
    assert expect_error(ValueError, sep=1, flush=BadTruth()) is failure
    assert print("explicit", file=explicit) is None
    del sys.stdout
    missing_stdout = expect_error(RuntimeError, sep=1)
    assert str(missing_stdout) == "lost sys.stdout"
    assert getattr(missing_stdout, "__context__", None) is None
    assert print("still explicit", file=explicit) is None
finally:
    sys.stdout = saved_stdout
assert events == []
assert explicit.getvalue() == "explicit\nexplicit\nstill explicit\n"

assert str(expect_error(TypeError, sep=2, end=2, file=selected)).startswith("sep")
assert str(expect_error(TypeError, 1, end=2, file=selected)).startswith("end")
expect_error(AttributeError, BadConversion(), file=object())
expect_error(TypeError, NonString(), file=selected)
assert events == [("selected", "lookup write")]

events.clear()
assert expect_error(ValueError, "ok", BadConversion(), file=selected, flush=True) is failure
assert events == [
    ("selected", "lookup write"), ("selected", "write", "ok"),
    ("selected", "lookup write"), ("selected", "write", " "),
    ("selected", "lookup write"), "failed conversion",
]

events.clear()
assert expect_error(ValueError, "ok", end="!", file=BadWriter("bad"), flush=True) is failure
assert events == [
    ("bad", "lookup write"), ("bad", "write", "ok"),
    ("bad", "lookup write"), ("bad", "write", "!"),
]

events.clear()
assert expect_error(ValueError, file=BadFlush("bad"), flush=True) is failure
assert events == [
    ("bad", "lookup write"), ("bad", "write", "\n"),
    ("bad", "lookup flush"), ("bad", "flush"),
]


class WriteOnly:
    def write(self, value):
        events.append(value)


events.clear()
print("ok", file=WriteOnly())
expect_error(AttributeError, "also written", file=WriteOnly(), flush=True)
assert events == ["ok", "\n", "also written", "\n"]

# Give the module slot the only reference before calling print.
# Observe the write and flush after __str__ replaces that reference.
events.clear()
try:
    sys.stdout = Recorder("unaliased")
    print(ReassignStdout(), flush=True)
finally:
    sys.stdout = saved_stdout
assert events == [
    ("unaliased", "lookup write"), "convert value", ("unaliased", "write", "1"),
    ("unaliased", "lookup write"), ("unaliased", "write", "\n"),
    ("unaliased", "lookup flush"), ("unaliased", "flush"),
]
