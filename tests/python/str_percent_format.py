assert "%.2s" % "\U0001f331\u6f22x" == "\U0001f331\u6f22"
assert "%05s" % "x" == "    x"
assert "%-5.2r" % "abcd" == "'a   "
assert "%.s" % "x" == ""

assert "%s" % 42 == "42"
assert "%s" % ((1, 2),) == "(1, 2)"
assert "%s" % ("a\x00b",) == "a\x00b"
assert "a\x00b" % () == "a\x00b"
assert "%%" % () == "%"
assert str.__mod__("%s", 3) == "3"
assert str.__rmod__("value", "%s") == "value"
assert str.__rmod__("value", 3) is NotImplemented
format_string = "%s"
format_string %= 7
assert format_string == "7"

class TupleSubclass(tuple):
    def __len__(self):
        raise AssertionError("tuple payload length must be used")

    def __getitem__(self, key):
        raise AssertionError("tuple payload element must be used")

assert "%s:%s" % TupleSubclass(("test", 7)) == "test:7"

class StringSubclass(str):
    def __str__(self):
        return "string override"

    def __repr__(self):
        return "repr override"

    def __getitem__(self, key):
        raise AssertionError("format must use the underlying payload")

assert "%s %r" % (StringSubclass("x"), StringSubclass("x")) == "string override repr override"
assert StringSubclass("%s") % 9 == "9"
assert (StringSubclass("%s") % 9).__class__ is str

class Reflected(str):
    def __rmod__(self, other):
        return "reflected " + other

def same_site(fmt, value):
    return fmt % value

assert same_site("%s", "x") == "x"
assert same_site("%s", Reflected("x")) == "reflected %s"
assert same_site("%s", 3) == "3"
assert same_site(12, 5) == 2
assert same_site("%s", "y") == "y"

def expect_error(exception, fmt, arguments):
    try:
        fmt % arguments
    except exception:
        return
    raise AssertionError("expected a formatting error")

expect_error(TypeError, "%s %s", ("one",))
expect_error(TypeError, "%s", (1, 2))
expect_error(TypeError, "%%", 42)
expect_error(TypeError, "plain", "unused")
expect_error(TypeError, "%q", ())
expect_error(ValueError, "%q", 1)
expect_error(ValueError, "%", ())
expect_error(ValueError, "%5%", (1,))
expect_error(ValueError, "%999999999999999999999999s", "x")

try:
    str.__mod__(42, "value")
except TypeError:
    pass
else:
    raise AssertionError("expected invalid receiver to fail")

try:
    str.__rmod__(42, "%s")
except TypeError:
    pass
else:
    raise AssertionError("expected invalid reflected receiver to fail")
