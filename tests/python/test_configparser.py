# Some parse error cases are adapted from CPython Lib/test/test_configparser.py
# v3.14.10. Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import os
import sys

from configparser import (
    DEFAULTSECT, DuplicateOptionError, DuplicateSectionError, Error, InvalidWriteError,
    MissingSectionHeaderError, MultilineContinuationError, NoOptionError,
    NoSectionError, ParsingError, RawConfigParser,
)
from io import BufferedReader, FileIO, StringIO, TextIOWrapper
from pathlib import Path, PurePosixPath
from tempfile import mkdtemp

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

def check_items():
    parser = RawConfigParser({"first": "default", "Shared": "default"}, default_section="BASE")
    parser.read_string("[s]\nlast = %(first)s\nSHARED = section\n[empty]\n")
    expected = [("first", "default"), ("shared", "section"), ("last", "%(first)s")]
    items = parser.items("s")
    assert items == expected
    items.clear()
    assert parser.items(section="s", raw=True) == expected
    assert parser.items("s", True, {"FIRST": None, "SHARED": 41, "shared": 42, "extra": 1}) == [
        ("first", None), ("shared", 42), ("last", "%(first)s"),
    ]
    assert parser.items("BASE", vars={"shared": 42}) == [("first", "default"), ("shared", 42)]
    assert parser.items("empty") == [("first", "default"), ("shared", "default")]
    assert RawConfigParser().items(DEFAULTSECT, vars={"extra": 1}) == []

    for section in (DEFAULTSECT, "", None, "missing"):
        try:
            parser.items(section)
        except NoSectionError as error:
            assert error.section == section
            assert isinstance(error.__context__, KeyError)
        else:
            assert False

    try:
        parser.items([])
    except TypeError:
        pass
    else:
        assert False


check_items()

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


def check_read_text_stream(stream):
    parser = RawConfigParser()
    assert parser.read_file(stream) is None
    assert parser.sections() == ["S"]
    assert parser.get("S", "name") == "caf\u00e9\nsecond line"
    assert parser.getboolean("S", "flag") is True
    assert parser.get("S", "shared") == "inherited"


stream_config = (
    "[DEFAULT]\r\nshared = inherited\r\n[S]\n"
    + "name = caf\u00e9\r\n  second line\r\nflag = yes"
)
with StringIO(stream_config) as stream:
    check_read_text_stream(stream)

path = "clover-configparser-stream-" + str(os.getpid())
raw = FileIO(path, "x")
try:
    with raw:
        raw.write(stream_config.encode("utf-8"))
    with TextIOWrapper(BufferedReader(FileIO(path), 2)) as stream:
        check_read_text_stream(stream)
finally:
    os.unlink(path)


def check_filename_reads(directory, first, last, malformed, undecodable):
    parser = RawConfigParser()
    missing = directory + "/missing"
    assert parser.read(filenames=first) == [first]
    assert parser.get("S", "name") == "caf\u00e9"
    assert parser.read(Path(first), encoding="utf-8") == [first]
    filenames = iter([missing, PurePosixPath(first), directory, first + "/child", last, last])
    assert parser.read(filenames, "utf-8") == [first, last, last]
    assert parser.get("S", "name") == "last"
    assert parser.get("S", "first_only") == "yes"
    assert parser.read([]) == []
    assert parser.read(missing) == []

    parser = RawConfigParser()
    malformed_path = PurePosixPath(malformed)
    try:
        parser.read([first, malformed_path, last])
    except DuplicateOptionError as error:
        assert error.source is malformed_path
        assert error.lineno == 3
    else:
        assert False
    assert parser.get("S", "name") == "caf\u00e9"
    assert parser.get("partial", "key") == "first"

    try:
        parser.read([undecodable, last], encoding="utf-8")
    except UnicodeDecodeError:
        pass
    else:
        assert False
    assert parser.get("S", "name") == "caf\u00e9"

    unknown_encoding = "unknown-configparser-encoding"
    assert parser.read(missing, encoding=unknown_encoding) == []
    try:
        parser.read(first, encoding=unknown_encoding)
    except LookupError:
        pass
    else:
        assert False
    assert parser.read([], encoding=1) == []
    try:
        parser.read(missing, encoding=1)
    except TypeError:
        pass
    else:
        assert False

    class ObservedPath(PurePosixPath):
        def __fspath__(self):
            self.resolutions += 1
            return PurePosixPath.__fspath__(self)

    observed = ObservedPath(first)
    observed.resolutions = 0
    assert parser.read(observed) == [first]
    expected_resolutions = 1 if sys.implementation.name == "clovervm" else 2
    assert observed.resolutions == expected_resolutions
    for filename in (observed, missing):
        try:
            parser.read(filename, encoding="\ud800")
        except UnicodeEncodeError:
            pass
        else:
            assert False, "a malformed encoding should fail before opening"
    assert observed.resolutions == expected_resolutions

    class FailingFilenames:
        def __init__(self, parser, filename):
            self.parser = parser
            self.filename = filename
            self.first = True

        def __iter__(self):
            return self

        def __next__(self):
            if self.first:
                self.first = False
                return self.filename
            assert self.parser.get("S", "name") == "last"
            raise OSError("filename iteration failed")

    try:
        parser.read(FailingFilenames(parser, last))
    except OSError as error:
        assert str(error) == "filename iteration failed"
    else:
        assert False
    assert parser.get("S", "name") == "last"


directory = mkdtemp(prefix="clover-configparser-")
paths = []
try:
    for entry in (
        ("first.ini", b"[S]\rname=caf\xc3\xa9\r\nfirst_only=yes\n"),
        ("last.ini", b"[S]\nname=last\n"),
        ("malformed.ini", b"[partial]\nkey=first\nkey=second\n"),
        ("undecodable.ini", b"[invalid]\nkey=\xff\n"),
    ):
        filename = directory + "/" + entry[0]
        with FileIO(filename, "xb") as output:
            paths.append(filename)
            output.write(entry[1])
    check_filename_reads(directory, paths[0], paths[1], paths[2], paths[3])
finally:
    for filename in paths:
        os.unlink(filename)
    os.rmdir(directory)


def check_mutation():
    parser = RawConfigParser(default_section="base", strict=False)
    assert parser.add_section(section="S") is None
    assert parser.add_section("s") is None
    assert parser.add_section(12) is None
    assert parser.add_section("") is None
    for section in (None, "", 0, "base"):
        assert parser.set(section, "Shared", "default") is None
    assert parser.defaults() == {"shared": "default"}
    assert not parser.has_section("base")
    assert parser.remove_section(section="base") is False
    assert parser.remove_option("S", "SHARED") is False
    assert parser.set("S", option="Shared", value="local") is None
    assert parser.set("S", " Second ", 42) is None
    assert parser.set("S", "SHARED", "overwritten") is None
    assert parser.options("S") == ["shared", " second "]
    assert parser.get("S", " second ") == 42
    assert parser.remove_option("S", "shared") is True
    assert parser.get("S", "shared") == "default"
    parser.set("S", "Shared", "reinserted")
    assert parser.options("S") == [" second ", "shared"]
    assert parser.remove_option(None, "SHARED") is True
    assert parser.remove_option("", "Shared") is False
    assert parser.get("S", "shared") == "reinserted"
    assert parser.remove_section("s") is True
    assert parser.remove_section("s") is False
    parser.add_section("s")
    assert parser.sections() == ["S", 12, "", "s"]

    try:
        parser.add_section("base")
    except ValueError as error:
        assert error.args == ("Invalid section name: 'base'",)
    else:
        assert False
    try:
        parser.add_section("s")
    except DuplicateSectionError as error:
        assert error.args == ("s", None, None)
    else:
        assert False
    for mutate in (parser.set, parser.remove_option):
        try:
            mutate("missing", "x")
        except NoSectionError as error:
            assert error.args == ("missing",)
        else:
            assert False

    case_sensitive = CaseSensitive()
    case_sensitive.add_section("s")
    value = ["keep the raw object"]
    case_sensitive.set("s", "Key", value)
    case_sensitive.set("s", "key", True)
    assert case_sensitive.get("s", "Key") is value
    assert case_sensitive.remove_option("s", "key") is True
    assert case_sensitive.options("s") == ["Key"]


def check_write_round_trip(allow_no_value, spaced):
    def new_parser():
        return RawConfigParser(
            allow_no_value=allow_no_value, delimiters=("=>", ":"), default_section="base",
        )

    parser = new_parser()
    parser.read_string("[empty]\n[S]\n# comment\nOld: from reading")
    parser.set("base", "Inherited", "default")
    parser.set("S", "Mixed", "one\r\ntwo\rthree\nfour")
    parser.set("S", "Flag")
    parser.set("S", "Literal", "%")
    parser.set("S", "Number", 42)
    stream = StringIO()
    if spaced:
        assert parser.write(fp=stream) is None
        delimiter = " => "
    else:
        assert parser.write(stream, space_around_delimiters=False) is None
        delimiter = "=>"
    flag_line = "flag\n" if allow_no_value else "flag" + delimiter + "None\n"
    assert stream.getvalue() == (
        "[base]\ninherited" + delimiter + "default\n\n[empty]\n\n[S]\nold"
        + delimiter + "from reading\nmixed" + delimiter + "one\n\ttwo\n\tthree\n\tfour\n"
        + flag_line + "literal" + delimiter + "%\nnumber" + delimiter + "42\n\n"
    )
    stream.seek(0)
    restored = new_parser()
    restored.read_file(stream)
    assert restored.sections() == ["empty", "S"]
    assert restored.options("S") == ["old", "mixed", "flag", "literal", "number", "inherited"]
    assert restored.get("S", "mixed") == "one\ntwo\nthree\nfour"
    assert restored.get("S", "flag") == (None if allow_no_value else "None")
    assert restored.get("S", "literal") == "%"
    assert restored.getint("S", "number") == 42
    assert restored.get("S", "inherited") == "default"


def check_invalid_write():
    for case in (
        ("bad:=>key", "contains delimiter =>"),
        ("bad:key", "contains delimiter :"),
        ("[section]:tail", "begins with section pattern"),
        ("[]]", "begins with section pattern"),
    ):
        key = case[0]
        reason = case[1]
        parser = RawConfigParser(delimiters=("=>", ":"))
        parser.add_section("s")
        parser.set("s", "good", 1)
        parser.set("s", key, 2)
        stream = StringIO()
        try:
            parser.write(stream, False)
        except InvalidWriteError as error:
            assert isinstance(error, Error)
            assert error.args == ("Cannot write key " + key + "; " + reason,)
        else:
            assert False
        assert stream.getvalue() == "[s]\ngood=>1\n"

    parser = RawConfigParser()
    parser.add_section(12)
    for key in ("[]", " [s]", "[x\ny]", "#comment"):
        parser.set(12, key, 3)
    stream = StringIO()
    parser.write(stream)
    assert stream.getvalue() == "[12]\n[] = 3\n [s] = 3\n[x\ny] = 3\n#comment = 3\n\n"
    parser = CaseSensitive()
    parser.set(None, 1, "value")
    stream = StringIO()
    try:
        parser.write(stream)
    except TypeError:
        pass
    else:
        assert False
    assert stream.getvalue() == "[DEFAULT]\n"


def check_write_converted_text():
    class ConvertedText(str):
        def __str__(self):
            return self

        def __repr__(self):
            return self

        def __add__(self, other):
            raise AssertionError("unexpected addition")

        def __radd__(self, other):
            raise AssertionError("unexpected reverse addition")

    class RawValue(str):
        def __str__(self):
            return self

        def replace(self, old, new):
            return self

        def __radd__(self, other):
            assert other == " = "
            return 17

    section = ConvertedText("S")
    parser = CaseSensitive(default_section=section)
    for mutate in (parser.set, parser.remove_option):
        try:
            mutate(ConvertedText("missing"), "key")
        except NoSectionError as error:
            assert str(error) == "No section: missing"
        else:
            assert False
    try:
        parser.add_section(section)
    except ValueError as error:
        assert error.args == ("Invalid section name: S",)
    else:
        assert False
    parser.default_section = DEFAULTSECT
    parser.add_section(section)
    try:
        parser.add_section(section)
    except DuplicateSectionError as error:
        assert str(error) == "Section S already exists"
    else:
        assert False
    parser.set(section, ConvertedText("key"), "value")
    parser.set(section, "converted", RawValue("raw"))
    serialized = "[S]\nkey = value\nconverted17\n"
    stream = StringIO()
    parser.write(stream)
    assert stream.getvalue() == serialized + "\n"
    for key in (ConvertedText("[bad]"), ConvertedText("bad:key")):
        parser.set(section, key, "value")
        stream = StringIO()
        try:
            parser.write(stream)
        except InvalidWriteError:
            pass
        else:
            assert False
        assert stream.getvalue() == serialized
        parser.remove_option(section, key)


def check_read_dict():
    parser = RawConfigParser(default_section="Base")
    assert parser.read_dict(dictionary={
        "Base": {"COMMON": False},
        12: {"First": 3.5, 7: True, "flag": None, " literal ": "%(raw)s"},
        "DEFAULT": {},
        "": {"empty": 0},
    }) is None
    assert parser.sections() == ["12", "DEFAULT", ""]
    assert list(parser.defaults().items()) == [("common", "False"), ("empty", "0")]
    assert parser.options("12") == ["first", "7", "flag", " literal ", "common", "empty"]
    assert parser.get("12", "FIRST") == "3.5"
    assert parser.get("12", "7") == "True"
    assert parser.get("12", "FLAG") is None
    assert parser.get("12", " literal ") == "%(raw)s"

    assert parser.read_dict({"12": {"FIRST": "next call"}}) is None
    assert parser.get("12", "first") == "next call"
    try:
        parser.read_dict({"12": {"FIRST": 1, "first": 2, "skipped": 3}}, "overrides")
    except DuplicateOptionError as error:
        assert error.args == ("12", "first", "overrides", None)
        assert str(error) == "While reading from 'overrides': option 'first' in section '12' already exists"
    else:
        assert False
    assert parser.get("12", "first") == "1"
    assert not parser.has_option("12", "skipped")
    try:
        parser.read_dict({12: {}, "12": {"skipped": 3}}, source="unused")
    except DuplicateSectionError as error:
        assert error.args == ("12", None, None)
    else:
        assert False
    assert not parser.has_option("12", "skipped")

    parser = RawConfigParser(default_section="1")
    try:
        parser.read_dict({1: {"kept": True}, "1": {"skipped": True}})
    except ValueError as error:
        assert error.args == ("Invalid section name: '1'",)
    else:
        assert False
    assert parser.sections() == []
    assert parser.defaults() == {"kept": "True"}

    parser = RawConfigParser(strict=False, default_section="1")
    parser.read_dict({
        1: {"A": "first"}, "1": {"a": "last"},
        2: {"B": 1, "b": 2, "c": 3}, "s": {}, "2": {"B": 4},
    })
    assert parser.sections() == ["2", "s"]
    assert parser.defaults() == {"a": "last"}
    assert parser.options("2") == ["b", "c", "a"]
    assert parser.get("2", "b") == "4"


check_mutation()
for allow_no_value in (False, True):
    for spaced in (False, True):
        check_write_round_trip(allow_no_value, spaced)
check_invalid_write()
check_write_converted_text()
check_read_dict()
