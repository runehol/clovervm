# Some parse error cases are adapted from CPython Lib/test/test_configparser.py
# v3.14.10. Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from configparser import (
    DEFAULTSECT, DuplicateOptionError, DuplicateSectionError, Error,
    MissingSectionHeaderError, MultilineContinuationError, NoOptionError,
    NoSectionError, ParsingError, RawConfigParser,
)

p = RawConfigParser({"Number": 4, "z": "last", " padded ": True})
assert p.defaults() == {"number": 4, "z": "last", " padded ": True}
assert p.read_string(
    "[DEFAULT]\nBoolean = yEs\n[Zulu]\nZ = local\nFirst : %(literal)s\n"
    + "size = 2.5\nnumber = 1_024\n[alpha]\nlabel = final"
) is None
assert p.read_string("[Zulu]\nFirst=replaced\nSecond=added") is None
assert p.sections() == ["Zulu", "alpha"]
assert list(p.defaults()) == ["number", "z", " padded ", "boolean"]
assert p.options("Zulu") == ["z", "first", "size", "number", "second", " padded ", "boolean"]
assert not p.has_section(DEFAULTSECT)
assert not p.has_section("zulu")
assert p.has_option(None, "BOOLEAN")
assert p.has_option("Zulu", "BOOLEAN")
assert not p.has_option("missing", "BOOLEAN")
assert p.get("Zulu", "FIRST") == "replaced"
assert p.get("alpha", "z") == "last"
assert p.get("Zulu", "NUMBER", vars={"nUmBeR": 9}) == "9"
assert p.get("Zulu", "number", vars={"NUMBER": None}) is None
assert p.get(DEFAULTSECT, "number") == 4
assert p.getint("Zulu", "Number", raw=True) == 1024
assert p.getfloat("Zulu", "size") == 2.5
assert p.getboolean("Zulu", "BOOLEAN") is True
assert p.get("missing", "z", vars={"z": True}, fallback=None) is None
fallback = object()
assert p.getint("Zulu", "missing", fallback=fallback) is fallback
assert p.getfloat("missing", "size", fallback=fallback) is fallback
assert p.getboolean("Zulu", "missing", fallback=fallback) is fallback
assert p.read_string(None) is None
p.defaults()["message"] = "from defaults()"
assert p.get("Zulu", "MESSAGE") == "from defaults()"
assert p.getint("Zulu", "number", vars={"number": "\uff11_\uff12"}) == 12
assert p.getfloat("Zulu", "size", vars={"size": "\u0661.\u0662"}) == 1.2
assert p.getboolean("Zulu", "BOOLEAN", vars={"boolean": "oFF"}) is False

try:
    p.get("Zulu", "MISSING")
except NoOptionError as error:
    assert error.args == ("missing", "Zulu")
    assert error.option == "missing"
    assert error.section == "Zulu"
else:
    assert False
try:
    p.options(DEFAULTSECT)
except NoSectionError as error:
    assert error.section == DEFAULTSECT
else:
    assert False
try:
    p.getint("Zulu", "first", fallback=3)
except ValueError:
    pass
else:
    assert False
try:
    p.getboolean("Zulu", "first", fallback=False)
except ValueError:
    pass
else:
    assert False

class CaseSensitive(RawConfigParser):
    def optionxform(self, option):
        return option

p = CaseSensitive({"K": "default"})
p.read_string("[s]\nKey=upper\nkey=lower")
assert p.options("s") == ["Key", "key", "K"]
assert p.get("s", "Key") == "upper"
assert p.get("s", "key") == "lower"

p = RawConfigParser()
p.read_string("[DEFAULT]\nx=1\n[DEFAULT]\ny=2\n[s]\nx=local")
try:
    p.read_string("[s]\nx=one\n[s]\nx=two", source="layer")
except DuplicateSectionError as error:
    assert error.args == ("s", "layer", 3)
else:
    assert False
assert p.get("s", "x") == "one"

try:
    p.read_string("[DEFAULT]\nx=kept\n[DEFAULT]\nX=duplicate")
except DuplicateOptionError as error:
    assert error.args == (DEFAULTSECT, "x", "<string>", 4)
else:
    assert False
assert p.defaults()["x"] == "kept"

p = RawConfigParser(
    default_section="base", delimiters=("=>", "="),
    inline_comment_prefixes=("#",), strict=False,
)
p.read_file([
    "[base]", "n=>1", "[S]]trailing", "key => first#literal ", "",
    "\t#comment-only", "  [looks like a section] # comment",
    "  tail", "value=x ;literal", "[S]]", "VALUE => Overwritten",
    "esc = %(literal)s",
])
assert p.sections() == ["S]"]
assert p.get("S]", "n") == "1"
assert p.get("S]", "key") == "first#literal\n\n[looks like a section]\ntail"
assert p.get("S]", "value") == "Overwritten"
assert p.get("S]", "esc") == "%(literal)s"

p = RawConfigParser(allow_no_value=True)
try:
    p.read_string("[s]\nflag\n  more", source="flags")
except MultilineContinuationError as error:
    assert isinstance(error, ParsingError)
    assert error.args == ("flags", 3, "  more")
else:
    assert False
assert p.get("s", "flag") is None

p = RawConfigParser(empty_lines_in_values=False)
try:
    p.read_string("[s]\nkey=one\n # break\n  broken\n&bad\ny=2\n")
except ParsingError as error:
    assert error.source == "<string>"
    assert error.errors == [(4, "  broken\n"), (5, "&bad\n")]
    assert error.args == ("<string>",)
else:
    assert False
assert p.get("s", "key") == "one"
assert p.get("s", "y") == "2"

class Lines:
    name = "rows.ini"

    def __init__(self, rows):
        self.rows = iter(rows)
        self.count = 0

    def __iter__(self):
        return self

    def __next__(self):
        value = next(self.rows)
        self.count += 1
        return value

lines = Lines(["; comment\r\n", "no=section\r\n", "[unused]\n"])
try:
    RawConfigParser().read_file(lines)
except MissingSectionHeaderError as error:
    assert isinstance(error, Error)
    assert error.source == "rows.ini"
    assert error.lineno == 2
    assert error.line == "no=section\r\n"
else:
    assert False
assert lines.count == 2

p = RawConfigParser()
lines = Lines(["[s]", "bad", "k=one", "  two", "K=duplicate", "not consumed"])
try:
    p.read_file(lines, "")
except DuplicateOptionError as error:
    assert error.source == ""
    assert error.lineno == 5
else:
    assert False
assert lines.count == 5
assert p.get("s", "k") == "one\ntwo"

class BrokenLines(Lines):
    def __next__(self):
        if self.count == 4:
            assert p.get("s", "key") == ["one", "two"]
            raise RuntimeError("iteration failed")
        return Lines.__next__(self)

p = RawConfigParser()
lines = BrokenLines(["[s]", "key=one", "  two", "bad"])
try:
    p.read_file(lines)
except RuntimeError as error:
    assert error.args == ("iteration failed",)
else:
    assert False
assert p.get("s", "key") == "one\ntwo"

class FailingSourceName:
    def __repr__(self):
        raise RuntimeError("source name failed")

p = RawConfigParser()
lines = Lines(["[s]", "key=one", "bad", "unread=2"])
try:
    p.read_file(lines, source=FailingSourceName())
except RuntimeError as error:
    assert error.args == ("source name failed",)
else:
    assert False
assert lines.count == 3
assert p.get("s", "key") == "one"

class IndentedLine(str):
    def __str__(self):
        return "  " + str.__str__(self)

p = RawConfigParser()
p.read_file(["[s]", "key=one", IndentedLine("two")])
assert p.get("s", "key") == "one\ntwo"

p = RawConfigParser()
p.read_string("[s]\r\nx=one\rtwo\u2028three\r\n")
assert p.get("s", "x") == "one\rtwo\u2028three"
