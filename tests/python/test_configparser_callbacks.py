from configparser import (
    DEFAULTSECT, DuplicateOptionError, NoSectionError, ParsingError, RawConfigParser,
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
