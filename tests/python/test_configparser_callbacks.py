from configparser import (
    DEFAULTSECT, DuplicateOptionError, InvalidWriteError, NoSectionError,
    ParsingError, RawConfigParser,
)


class BooleanText(str):
    def lower(self):
        self.calls += 1
        if self.calls == 1:
            return "yes"
        return "no"

value = BooleanText("yes")
value.calls = 0
parser = RawConfigParser({"enabled": value})
assert parser.getboolean(DEFAULTSECT, "enabled") is False
assert value.calls == 2

class Switch:
    def __init__(self):
        self.calls = 0

    def __bool__(self):
        self.calls += 1
        return self.calls > 1

strict = Switch()
parser = RawConfigParser(strict=strict)
try:
    parser.read_string("[s]\nk=1\nk=2")
except DuplicateOptionError as error:
    assert error.lineno == 3
else:
    assert False
assert strict.calls == 2

valueless = Switch()
parser = RawConfigParser(allow_no_value=valueless)
assert valueless.calls == 1
try:
    parser.read_string("[s]\nflag")
except ParsingError as error:
    assert error.errors == [(2, "flag")]
else:
    assert False
assert valueless.calls == 1

class Key(str):
    def __hash__(self):
        self.calls += 1
        if self.calls == self.raise_on:
            raise RuntimeError("extra lookup")
        return 12

key = Key("option")
key.calls = 0
key.raise_on = 0

class NormalizedKey(RawConfigParser):
    def optionxform(self, option):
        return key

parser = NormalizedKey()
parser.read_string("[s]\noption=value")
key.calls = 0
key.raise_on = 3
assert parser.get("s", "option") == "value"
assert key.calls == 2

parser = RawConfigParser()
parser.read_string("[s]\noption=value")
# Supply the same hash as the actual section string.
class SectionKey(Key):
    def __hash__(self):
        Key.__hash__(self)
        return hash("s")

section = SectionKey("s")
section.calls = 0
section.raise_on = 2
assert parser.options(section) == ["option"]
assert section.calls == 1

class InvalidVars(dict):
    def items(self):
        raise NoSectionError("vars callback")

assert parser.get("s", "option", vars=InvalidVars({"option": 7}), fallback=9) == 9

class TrimmedText(str):
    def strip(self):
        return self

    def startswith(self, prefix):
        raise RuntimeError("unexpected startswith")

parser = RawConfigParser(allow_no_value=True)
parser.read_file([TrimmedText("[s]"), TrimmedText("flag ")])
assert parser.options("s") == ["flag"]

class BlankDiagnosticLine(str):
    def __str__(self):
        return "  "

parser.read_file(["[s]", "key=one", BlankDiagnosticLine("other=two")])
assert parser.get("s", "key") == "one"
assert parser.get("s", "other") == "two"

try:
    RawConfigParser(inline_comment_prefixes=("#", 7))
except TypeError:
    pass
else:
    assert False

try:
    RawConfigParser(default_section=[])
except TypeError:
    pass
else:
    assert False


class EventRecorder:
    def __init__(self, events):
        self.events = events


def check_mutation_callbacks():
    events = []

    class Parser(RawConfigParser):
        def optionxform(self, option):
            self.events.append(("option", option))
            return option.lower()

    class Value(EventRecorder):
        def __bool__(self):
            self.events.append("truth")
            return False

    parser = Parser()
    parser.events = events
    value = Value(events)
    try:
        parser.set("missing", "Name", value)
    except NoSectionError:
        pass
    else:
        assert False
    assert events == ["truth"]

    class FailingValue:
        def __bool__(self):
            raise RuntimeError("value truth failed")

    try:
        parser.set("missing", "Name", FailingValue())
    except RuntimeError as error:
        assert error.args == ("value truth failed",)
    else:
        assert False
    assert events == ["truth"]
    parser.add_section("s")
    parser.set("s", "Name", value)
    assert events == ["truth", "truth", ("option", "Name")]
    assert parser.get("s", "name") is value
    assert parser.remove_option("s", "NAME") is True
    assert events[-2:] == [("option", "name"), ("option", "NAME")]


def check_write_callbacks():
    events = []

    class Spacing(EventRecorder):
        def __bool__(self):
            self.events.append("spacing")
            return False

    class Value(EventRecorder):
        def __str__(self):
            self.events.append("str")
            return "printed"

    class Sink(EventRecorder):
        @property
        def write(self):
            self.events.append("lookup")
            return self.consume

        def consume(self, text):
            self.events.append(text)
            if text == "a=printed\n":
                self.parser.set("s", "b", "new")
            return 0

    class FailingSink(EventRecorder):
        @property
        def write(self):
            self.events.append("lookup")
            if self.events[-2:] == ["str", "lookup"]:
                raise OSError("sink lookup failed")
            return self.events.append

    parser = RawConfigParser()
    assert parser.write(None, Spacing(events)) is None
    assert events == ["spacing"]
    events.clear()
    parser.add_section("s")
    parser.set("s", "a", Value(events))
    parser.set("s", "b", "old")
    sink = Sink(events)
    sink.parser = parser
    assert parser.write(sink, Spacing(events)) is None
    assert events == ["spacing", "lookup", "[s]\n", "str", "lookup",
                      "a=printed\n", "lookup", "b=new\n", "lookup", "\n"]
    events.clear()
    try:
        parser.write(FailingSink(events))
    except OSError as error:
        assert error.args == ("sink lookup failed",)
    else:
        assert False
    assert events == ["lookup", "[s]\n", "str", "lookup"]

    class ResizingSink(EventRecorder):
        def write(self, text):
            self.events.append(text)
            if text == "a = printed\n":
                self.parser.set("s", "c", "added")

    events.clear()
    sink = ResizingSink(events)
    sink.parser = parser
    try:
        parser.write(sink)
    except RuntimeError:
        pass
    else:
        assert False
    assert events == ["[s]\n", "str", "a = printed\n"]
    assert parser.get("s", "c") == "added"

    events.clear()
    parser = RawConfigParser()
    parser.add_section("s")
    parser.set("s", "[invalid]", Value(events))
    try:
        parser.write(Sink(events))
    except InvalidWriteError:
        pass
    else:
        assert False
    assert events == ["lookup", "[s]\n"]


def check_read_dict_callbacks(strict):
    events = []

    class Mapping(EventRecorder):
        def __init__(self, events, label, rows):
            EventRecorder.__init__(self, events)
            self.label = label
            self.rows = rows

        def items(self):
            self.events.append(("items", self.label))
            return iter(self.rows)

    class Text(EventRecorder):
        def __init__(self, events, label, text):
            EventRecorder.__init__(self, events)
            self.label = label
            self.text = text

        def __str__(self):
            self.events.append(("str", self.label))
            if self.text is None:
                raise RuntimeError(self.label)
            return self.text

    class Parser(RawConfigParser):
        def add_section(self, section):
            self.events.append(("add", section))
            return RawConfigParser.add_section(self, section)

        def optionxform(self, option):
            self.events.append(("xform", option))
            return option.lower() + "!"

        def set(self, section, option, value):
            self.events.append(("set", section, option, value))
            return RawConfigParser.set(self, section, option, value)

    parser = Parser(strict=strict)
    parser.events = events
    parser.add_section("s")
    parser.set("s", "a!", "preexisting")
    events.clear()
    options = Mapping(events, "options", [
        iter([Text(events, "first key", "A"), Text(events, "first value", "first")]),
        (Text(events, "second key", "a"), Text(events, "second value", "second")),
        ("valueless", None),
    ])
    later = Mapping(events, "later", [("kept", 1), ("stop", Text(events, "conversion failed", None))])
    dictionary = Mapping(events, "outer", [
        (Text(events, "section", "s"), options), ("later", later), ("unseen", {}),
    ])
    try:
        parser.read_dict(dictionary)
    except DuplicateOptionError as error:
        assert strict
        assert error.args == ("s", "a!", "<dict>", None)
    except RuntimeError as error:
        assert not strict
        assert error.args == ("conversion failed",)
    else:
        assert False
    prefix = [
        ("items", "outer"), ("str", "section"), ("add", "s"), ("items", "options"),
        ("str", "first key"), ("xform", "A"), ("str", "first value"),
        ("set", "s", "a!", "first"), ("xform", "a!"),
        ("str", "second key"), ("xform", "a"), ("str", "second value"),
    ]
    if strict:
        assert events == prefix
        assert parser.sections() == ["s"]
        assert parser.options("s") == ["a!!"]
        assert parser.get("s", "a!") == "first"
        events.clear()
        try:
            parser.read_dict({"s": {"a": "kept", "A": Text(events, "duplicate conversion failed", None)}})
        except RuntimeError as error:
            assert error.args == ("duplicate conversion failed",)
        else:
            assert False
        assert events == [
            ("add", "s"), ("xform", "a"), ("set", "s", "a!", "kept"), ("xform", "a!"),
            ("xform", "A"), ("str", "duplicate conversion failed"),
        ]
        assert parser.get("s", "a!") == "kept"
        return
    assert events == prefix + [
        ("set", "s", "a!", "second"), ("xform", "a!"),
        ("xform", "valueless"), ("set", "s", "valueless!", None), ("xform", "valueless!"),
        ("add", "later"), ("items", "later"),
        ("xform", "kept"), ("set", "later", "kept!", "1"), ("xform", "kept!"),
        ("xform", "stop"), ("str", "conversion failed"),
    ]
    assert parser.sections() == ["s", "later"]
    assert parser.get("s", "a!") == "second"
    assert parser.get("s", "valueless!") is None
    assert parser.get("later", "kept!") == "1"
    assert parser.options("later") == ["kept!!"]


def check_read_dict_pair_failure():
    class Rows:
        def items(self):
            return [("kept", 1), self.bad_row]

    rows = Rows()
    rows.bad_row = iter(["too", "many", "items", "unconsumed"])
    parser = RawConfigParser()
    try:
        parser.read_dict({"s": rows})
    except ValueError as error:
        assert error.args == ("too many values to unpack (expected 2)",)
    else:
        assert False
    assert next(rows.bad_row) == "unconsumed"
    assert parser.options("s") == ["kept"]
    assert parser.get("s", "kept") == "1"

    rows.bad_row = iter(["short"])
    try:
        parser.read_dict({"t": rows})
    except ValueError as error:
        assert error.args == ("not enough values to unpack (expected 2, got 1)",)
        assert getattr(error, "__context__", None) is None
    else:
        assert False
    assert parser.options("t") == ["kept"]


def check_items_snapshot():
    events = []
    override = object()
    parser = RawConfigParser({"first": "default", "shared": "default"})
    parser.read_string("[s]\nshared=section\nlast=original")

    class Section(str):
        def __hash__(self):
            self.events.append("section hash")
            self.parser.defaults()["first"] = "changed in lookup"
            return hash("s")

    class Vars:
        def __init__(self, events, parser, override):
            self.events = events
            self.parser = parser
            self.override = override

        def __bool__(self):
            self.events.append("vars bool")
            self.parser.defaults()["extra"] = "changed in vars"
            return True

        def items(self):
            self.events.append("vars items")
            self.parser.set("s", "last", "changed in items")
            return iter([iter(["SHARED", self.override]), ("UNUSED", 42)])

    def transform(key):
        events.append(("transform", key))
        return key.lower()

    class Raw:
        def __init__(self, events, parser):
            self.events = events
            self.parser = parser

        def __bool__(self):
            self.events.append("raw bool")
            self.parser.remove_section("s")
            return False

    parser.optionxform = transform
    section = Section("s")
    section.events = events
    section.parser = parser
    result = parser.items(section, Raw(events, parser), Vars(events, parser, override))
    assert events == [
        "section hash", "vars bool", "vars items", ("transform", "last"),
        ("transform", "SHARED"), ("transform", "UNUSED"), "raw bool",
    ]
    assert result == [("first", "default"), ("shared", override), ("last", "original")]
    assert result[1][1] is override
    assert parser.defaults() == {
        "first": "changed in lookup", "shared": "default", "extra": "changed in vars",
    }
    assert parser.sections() == []


def check_items_failures():
    events = []
    parser = RawConfigParser()
    failure = RuntimeError("callback failed")

    class Vars:
        def __init__(self, events, truth, rows):
            self.events = events
            self.truth = truth
            self.rows = rows

        def __bool__(self):
            self.events.append("vars bool")
            return self.truth

        def items(self):
            self.events.append("vars items")
            return self.rows

    class Raw:
        def __init__(self, events, failure):
            self.events = events
            self.failure = failure

        def __bool__(self):
            self.events.append("raw bool")
            raise self.failure

    def transform(key):
        events.append(("transform", key))
        if key == "fail":
            raise failure
        return key

    parser.optionxform = transform
    raw = Raw(events, failure)
    try:
        parser.items("missing", raw, Vars(events, True, []))
    except NoSectionError:
        assert events == []
    else:
        assert False

    try:
        parser.items(DEFAULTSECT, raw, Vars(events, False, []))
    except RuntimeError as error:
        assert error is failure
        assert events == ["vars bool", "raw bool"]
    else:
        assert False

    events.clear()
    try:
        parser.items(DEFAULTSECT, raw, Vars(events, True, [("first", 1), ("fail", 2)]))
    except RuntimeError as error:
        assert error is failure
        assert events == ["vars bool", "vars items", ("transform", "first"), ("transform", "fail")]
        assert parser.defaults() == {}
    else:
        assert False

    events.clear()
    row = iter(["key", "value", "surplus", "unconsumed"])
    try:
        parser.items(DEFAULTSECT, raw, Vars(events, True, [row]))
    except ValueError:
        assert events == ["vars bool", "vars items"]
        assert next(row) == "unconsumed"
    else:
        assert False


check_mutation_callbacks()
check_write_callbacks()
check_read_dict_callbacks(True)
check_read_dict_callbacks(False)
check_read_dict_pair_failure()
check_items_snapshot()
check_items_failures()
