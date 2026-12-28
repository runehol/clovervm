from configparser import (
    ConfigParser,
    Error,
    InterpolationDepthError,
    InterpolationError,
    InterpolationMissingOptionError,
    InterpolationSyntaxError,
    MAX_INTERPOLATION_DEPTH,
    NoSectionError,
    RawConfigParser,
)
import io
import os
from tempfile import mkdtemp


def check_get_and_items():
    parser = ConfigParser({"Root": "/default", "PORT": 80})
    parser.read_string(
        "[DEFAULT]\nshared = %(root)s/default\n"
        + "[s]\nroot = /section\npath = %(Root)s/%%/%(shared)s\n"
        + "[other]\nroot = /other\n"
    )
    assert parser.defaults()["port"] == "80"
    assert parser.get("DEFAULT", "shared") == "/default/default"
    assert parser.get("s", "path") == "/section/%//section/default"
    assert parser.get("other", "shared") == "/other/default"
    assert parser.get("s", "path", raw=True) == "%(Root)s/%%/%(shared)s"
    assert parser.get("s", "path", vars={"ROOT": "/call"}) == "/call/%//call/default"
    assert parser.get("s", "path", vars={"ROOT": 5}) == "5/%/5/default"
    assert parser.get("missing", "path", fallback="%(root)s") == "%(root)s"
    assert parser.get("s", "missing", fallback=None) is None

    assert parser.items("s", vars={"root": "%(EXTRA)s", "extra": "/temp"}) == [
        ("root", "/temp"), ("port", "80"), ("shared", "/temp/default"),
        ("path", "/temp/%//temp/default"),
    ]
    assert parser.items("s", raw=True, vars={"PORT": 81, "extra": "/temp"}) == [
        ("root", "/section"), ("port", 81), ("shared", "%(root)s/default"),
        ("path", "%(Root)s/%%/%(shared)s"),
    ]
    parser.set("s", "root", "/later")
    assert parser.get("s", "path") == "/later/%//later/default"


def check_typed_getters_and_write():
    parser = ConfigParser({"N": 42, "ratio": 1.25, "switch": "yes"})
    parser.read_dict({"values": {"count": "%(n)s", "rate": "%(ratio)s", "flag": "%(switch)s"}})
    assert parser.getint("values", "count") == 42
    assert parser.getint("values", "count", vars={"N": 17}) == 17
    assert parser.getfloat("values", "rate") == 1.25
    assert parser.getboolean("values", "flag") is True
    assert parser.getboolean("values", "flag", vars={"switch": "off"}) is False
    assert parser.getint("values", "absent", fallback="17") == "17"
    assert parser.getfloat("missing", "rate", fallback=None) is None
    try:
        parser.getint("values", "count", raw=True, fallback=0)
    except ValueError:
        pass
    else:
        assert False

    with io.StringIO() as stream:
        parser.write(stream)
        written = stream.getvalue()
    assert "count = %(n)s\n" in written
    raw = RawConfigParser()
    raw.read_string(written)
    assert raw.get("values", "count") == "%(n)s"
    raw.set("values", "count", "%d")
    assert raw.get("values", "count") == "%d"


def check_option_transformation():
    class CaseSensitiveParser(ConfigParser):
        def optionxform(self, option):
            return option

    parser = CaseSensitiveParser({"Root": "default"})
    parser.read_string("[s]\nroot = local\nvalue = %(Root)s/%(root)s/${root}\n")
    assert parser.get("s", "value") == "default/local/${root}"
    assert parser.get("s", "value", vars={"Root": "override"}) == "override/local/${root}"


class StartIgnoringString(str):
    def find(self, needle, start=0):
        # Bound a regression where the scanner trusts a stale offset.
        assert needle != "%" or start == 0
        return str.find(self, needle, start)

    def replace(self, old, new):
        return StartIgnoringString(str.replace(self, old, new))


def check_string_subclass():
    parser = ConfigParser({"word": "base"})
    parser.add_section("s")
    value = StartIgnoringString("%% %(word)s/%%")
    parser.set("s", "value", value)
    assert parser.get("s", "value", raw=True) is value
    assert parser.get("s", "value") == "% base/%"


class SliceableOverride:
    def __init__(self, tail, kind="%"):
        self.tail = tail
        self.kind = kind
        self.calls = []

    def find(self, needle):
        self.calls.append(("find", needle))
        return 0

    def __getitem__(self, key):
        self.calls.append(("slice", key.start, key.stop))
        if key.start == 1:
            return self.kind
        assert key.start == 2
        return self.tail


class FalseyReference(str):
    def __bool__(self):
        return False


class PrefixedOverride:
    def find(self, needle):
        return 1

    def __getitem__(self, key):
        if key.start is None:
            return "x"
        assert key.start == 1
        return FalseyReference("%(word)s")


def check_nonstring_override():
    parser = ConfigParser()
    parser.read_dict({"s": {"word": "base", "value": "stored"}})
    for case in (("", "%"), (" %(word)s/%%", "% base/%")):
        value = SliceableOverride(case[0])
        assert dict(parser.items("s", raw=True, vars={"value": value}))["value"] is value
        assert value.calls == []
        assert parser.items("s", vars={"value": value}) == [
            ("word", "base"), ("value", case[1]),
        ]
        assert value.calls == [("find", "%"), ("slice", 1, 2), ("slice", 2, None)]
    bad_reference = SliceableOverride("", "(")
    try:
        parser.items("s", vars={"value": bad_reference})
    except TypeError as error:
        assert str(error) == "expected string or bytes-like object, got 'SliceableOverride'"
    else:
        assert False
    assert bad_reference.calls == [("find", "%"), ("slice", 1, 2)]

    # A prefix slice is inspected immediately. An escape's tail starts a
    # fresh scan step and is truth-tested first.
    assert parser.items("s", vars={"value": PrefixedOverride()}) == [
        ("word", "base"), ("value", "xbase"),
    ]
    assert parser.items("s", vars={"value": SliceableOverride(FalseyReference("%(word)s"))}) == [
        ("word", "base"), ("value", "%"),
    ]


def check_lookup_errors():
    parser = ConfigParser({"bad_default": "%bare"})
    parser.read_string(
        "[s]\nmissing = %(NoSuCh)s\nnumber = %(missing)s\n"
        + "bad = prefix %d\nempty = %()s\nother = %(elsewhere:name)s\n"
        + "[elsewhere]\nname = value\n"
    )
    for case in (
        ("missing", "%(NoSuCh)s", "nosuch"),
        ("number", "%(missing)s", "nosuch"),
        ("other", "%(elsewhere:name)s", "elsewhere:name"),
    ):
        option = case[0]
        raw_value = case[1]
        reference = case[2]
        try:
            parser.get("s", option, fallback="unused")
        except InterpolationMissingOptionError as error:
            assert isinstance(error, InterpolationError)
            assert isinstance(error, Error)
            assert error.option == option
            assert error.section == "s"
            assert error.reference == reference
            assert error.args == (option, "s", raw_value, reference)
            assert str(error) == (
                "Bad value substitution: option " + repr(option)
                + " in section 's' contains an interpolation key " + repr(reference)
                + " which is not a valid option name. Raw value: " + repr(raw_value)
            )
        else:
            assert False

    for case in (
        ("bad", "'%' must be followed by '%' or '(', found: '%d'"),
        ("empty", "bad interpolation variable reference '%()s'"),
        ("bad_default", "'%' must be followed by '%' or '(', found: '%bare'"),
    ):
        option = case[0]
        message = case[1]
        try:
            parser.get("s", option)
        except InterpolationSyntaxError as error:
            assert error.args == (option, "s", message)
            assert str(error) == message
            assert repr(error) == message
        else:
            assert False
    assert parser.get("s", "bad", raw=True) == "prefix %d"
    try:
        parser.getint("s", "number", fallback=0)
    except InterpolationMissingOptionError:
        pass
    else:
        assert False


def check_validation_and_depth():
    parser = ConfigParser()
    parser.add_section("s")
    parser.set("s", "base", "end")
    try:
        parser.set("s", "option", "%% ok %(base)s %bad")
    except ValueError as error:
        assert str(error) == "invalid interpolation syntax in '%% ok %(base)s %bad' at position 5"
    else:
        assert False
    try:
        parser.read_dict({"s": {"ok": "kept", "bad": "%bare"}})
    except ValueError:
        assert parser.get("s", "ok") == "kept"
        assert not parser.has_option("s", "bad")
    else:
        assert False

    # Constructor and mutation validation have different timing. A percent
    # inside a reference name illustrates the separate validation pass.
    parser.set("s", "base%%name", "literal")
    parser.set("s", "ref", "%(base%%name)s")
    assert parser.get("s", "ref") == "literal"

    assert MAX_INTERPOLATION_DEPTH == 10
    for index in range(11):
        parser.set("s", "k" + str(index), "%(k" + str(index + 1) + ")s")
    parser.set("s", "k11", "end")
    parser.set("s", "cycle", "%(cycle)s")
    assert parser.get("s", "k1") == "end"
    for case in (("k0", "%(k1)s"), ("cycle", "%(cycle)s")):
        option = case[0]
        raw_value = case[1]
        try:
            parser.get("s", option)
        except InterpolationDepthError as error:
            assert error.args == (option, "s", raw_value)
            assert error.section == "s"
            assert error.option == option
            assert "cannot be substituted in 10 steps" in str(error)
        else:
            assert False


def check_valueless_options():
    parser = ConfigParser(allow_no_value=True)
    parser.read_dict({"s": {"flag": None}})
    assert parser.get("s", "flag") is None
    assert parser.items("s", raw=True) == [("flag", None)]
    assert parser.items("s") == [("flag", "")]
    parser.set("s", "ref", "%(flag)s")
    try:
        parser.get("s", "ref")
    except TypeError:
        pass
    else:
        assert False


def check_live_section_proxy():
    parser = ConfigParser(default_section="Base")
    parser.read_string(
        "[Base]\nHost=default\n[App]\nHost=local\nURL=https://%(HOST)s/\n"
        + "Broken=%(absent)s\n"
    )
    app = parser["App"]
    defaults = parser["Base"]
    assert app["uRL"] == "https://local/"
    assert "HOST" in app
    assert "Missing" not in app
    for name in ("app", "DEFAULT"):
        try:
            parser[name]
        except KeyError as error:
            assert error.args == (name,)
        else:
            assert False
    assert "Broken" in app
    try:
        app["Broken"]
    except InterpolationMissingOptionError:
        pass
    else:
        assert False

    parser["App"]["HOST"] = "updated"
    assert app["URL"] == "https://updated/"
    del parser["App"]["HOST"]
    assert app["URL"] == "https://default/"
    try:
        del app["HOST"]
    except KeyError as error:
        assert error.args == ("HOST",)
    else:
        assert False
    defaults["HOST"] = "new"
    assert app["URL"] == "https://new/"
    del defaults["Host"]
    try:
        app["HOST"]
    except KeyError as error:
        assert error.args == ("HOST",)
    else:
        assert False

    parser.remove_section("App")
    assert "URL" not in app
    try:
        app["URL"]
    except KeyError as error:
        assert error.args == ("URL",)
    else:
        assert False
    try:
        del app["URL"]
    except KeyError as error:
        assert error.args == ("URL",)
    else:
        assert False
    try:
        app["URL"] = "stale"
    except NoSectionError as error:
        assert error.section == "App"
    else:
        assert False
    parser.read_dict({"App": {"URL": "recreated"}})
    assert app["URL"] == "recreated"


def check_section_proxy_uses_stored_name():
    class FalseName(str):
        def __bool__(self):
            return False

    class UnhashableName(str):
        __hash__ = None

    for parser_type in (RawConfigParser, ConfigParser):
        parser = parser_type({"shared": "default"})
        try:
            parser[UnhashableName("DEFAULT")]
        except TypeError:
            pass
        else:
            assert False
        parser.add_section("Added")
        parser.read_string("[Parsed]\n")
        for name in ("Added", "Parsed"):
            parser.set(name, "local", "before")
            proxy = parser[FalseName(name)]
            assert "local" in proxy
            assert proxy["local"] == "before"
            proxy["SHARED"] = "updated"
            assert parser.get(name, "shared") == "updated"
            assert parser.defaults() == {"shared": "default"}
            del proxy["SHARED"]
            assert proxy["shared"] == "default"


def check_section_proxy_assignment():
    raw = RawConfigParser()
    raw.add_section("S")
    raw.set("S", "key", 7)
    assert raw["S"]["KEY"] == 7
    for pair in ((42, "text"), ("key", 8), ("key", None)):
        try:
            raw["S"][pair[0]] = pair[1]
        except TypeError:
            pass
        else:
            assert False
    assert raw["S"]["key"] == 7
    raw["S"]["key"] = "75%"
    assert raw["S"]["key"] == "75%"

    parser = ConfigParser(allow_no_value=True)
    parser.add_section("S")
    parser["DEFAULT"]["flag"] = None
    assert parser["S"]["flag"] is None
    try:
        parser["S"]["flag"] = "75%"
    except ValueError:
        pass
    else:
        assert False
    assert parser["S"]["flag"] is None


def check_disabled_interpolation():
    parser = ConfigParser(
        {"N": 42, "bare_default": "80%"}, dict, True,
        default_section="Base", interpolation=None,
    )
    parser.read_dict({"s": {
        "count": "%(n)s", "rate": "%(ratio)s", "flag": "%(switch)s",
        "ratio": 1.25, "switch": "yes", "valueless": None, "dict_percent": "75%",
    }})
    parser.set("s", "set_percent", "76%")
    view = parser["s"]
    parser["Base"]["shared"] = "%%"
    view["view_percent"] = "77%"
    assert view["count"] == "%(n)s"
    assert view["shared"] == "%%"
    assert view["view_percent"] == "77%"
    assert parser.get("s", "bare_default") == "80%"
    assert parser.get("s", "set_percent") == "76%"
    assert parser.get("s", "dict_percent") == "75%"
    assert parser.get("s", "count", raw=True) == "%(n)s"
    assert parser.get("s", "count", vars={"N": 99}) == "%(n)s"
    assert parser.items("s", vars={"COUNT": "%%", "extra": "unused"}) == [
        ("n", "42"), ("bare_default", "80%"), ("shared", "%%"),
        ("count", "%%"), ("rate", "%(ratio)s"), ("flag", "%(switch)s"),
        ("ratio", "1.25"), ("switch", "yes"), ("valueless", None),
        ("dict_percent", "75%"), ("set_percent", "76%"), ("view_percent", "77%"),
    ]
    assert parser.getint("s", "n") == 42
    assert parser.getfloat("s", "ratio") == 1.25
    assert parser.getboolean("s", "switch") is True
    assert parser.getint("s", "missing", fallback=0) == 0
    for case in (
        (parser.getint, "count"), (parser.getfloat, "rate"), (parser.getboolean, "flag"),
    ):
        getter = case[0]
        option = case[1]
        try:
            getter("s", option, fallback=0)
        except ValueError:
            pass
        else:
            assert False
    try:
        parser.set("s", "invalid", 7)
    except TypeError:
        pass
    else:
        assert False


def check_interpolation_constructor_errors():
    class StrategyLike:
        def before_get(self, parser, section, option, value, defaults):
            return value

    for selector in (False, True, 0, "", object(), StrategyLike()):
        try:
            ConfigParser(interpolation=selector)
        except TypeError:
            pass
        else:
            assert False
    try:
        ConfigParser(None, dict, False, None)
    except TypeError:
        pass
    else:
        assert False


def check_real_file():
    directory = mkdtemp(prefix="clover-configparser-interpolation-")
    path = directory + "/values.ini"
    try:
        with io.open(path, "wb") as stream:
            stream.write(b"[DEFAULT]\r\nroot = caf\xc3\xa9\r\n[s]\r\nvalue = %(ROOT)s/%%\r\n")
        parser = ConfigParser()
        assert parser.read([path + ".missing", path], encoding="utf-8") == [path]
        assert parser.get("s", "value") == "caf\u00e9/%"
        assert parser.get("s", "value", raw=True) == "%(ROOT)s/%%"
        literal = ConfigParser(interpolation=None)
        assert literal.read(path, encoding="utf-8") == [path]
        assert literal["s"]["value"] == "%(ROOT)s/%%"
    finally:
        if os.path.exists(path):
            os.unlink(path)
        os.rmdir(directory)


check_get_and_items()
check_typed_getters_and_write()
check_option_transformation()
check_string_subclass()
check_nonstring_override()
check_lookup_errors()
check_validation_and_depth()
check_valueless_options()
check_live_section_proxy()
check_section_proxy_uses_stored_name()
check_section_proxy_assignment()
check_disabled_interpolation()
check_interpolation_constructor_errors()
check_real_file()
