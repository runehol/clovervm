assert "%s %r %d %i %.2f %%" % ("x", "y", 4, -5, 1.125) == "x 'y' 4 -5 1.12 %"
assert "%(levelname)-8s %(name)s %(message)s" % {
    "levelname": "INFO", "name": "app.worker", "message": "finished"
} == "INFO     app.worker finished"
assert "%s" % 42 == "42"
assert "%s" % ((1, 2),) == "(1, 2)"
assert "%s" % ("a\x00b",) == "a\x00b"
assert "a\x00b" % () == "a\x00b"
assert "%.2s" % "\U0001f331\u6f22x" == "\U0001f331\u6f22"
assert "%05s" % "x" == "    x"
assert "%-5.2r" % "abcd" == "'a   "
assert "%.s" % "x" == ""
assert "%+08.3d" % 3 == "+0000003"
assert "%-08.3d" % 3 == "003     "
assert "%+ 08d" % 1 == "+0000001"
assert "%.0d" % 0 == "0"
assert "%d" % -3.9 == "-3"
assert "%d" % 1e25 == "10000000000000000905969664"
big = 10 ** 60
decimal = "1000000000000000000000000000000000000000000000000000000000000"
assert "%s" % big == decimal
assert "%r" % -big == "-" + decimal
assert "%d" % big == "%i" % big == decimal
assert "%f" % (10 ** 20) == "100000000000000000000.000000"
assert "%s %r" % (1.25, 1.25) == "1.25 1.25"
assert "%s:%r:%d:%i:%f" % (True, False, True, False, True) == "True:False:1:0:1.000000"
assert "%s:%r:%d:%i:%f" % (False, True, False, True, False) == "False:True:0:1:0.000000"
assert "%#.0f" % 2.0 == "2."
assert "%+.2f" % -0.0 == "-0.00"
assert "%+08.2f" % float("inf") == "+0000inf"
assert "%+08.2f" % float("-nan") == "+0000nan"
assert "% 08.3f" % 3.5 == " 003.500"
assert "%-08.3f" % 3.5 == "3.500   "
assert "%((x))s %()s" % {"(x)": "nested", "": "empty"} == "nested empty"
assert "%s %(x)s" % {"x": "A"} == "{'x': 'A'} A"
assert "plain %%" % {} == "plain %"
assert "%%" % () == "%"
assert str.__mod__("%d", 3) == "3"
assert str.__rmod__("value", "%s") == "value"
assert str.__rmod__("value", 3) is NotImplemented
format_string = "%d"
format_string %= 7
assert format_string == "7"

class TupleSubclass(tuple):
    def __len__(self):
        raise AssertionError("tuple payload length must be used")

    def __getitem__(self, key):
        raise AssertionError("tuple payload element must be used")

assert "%s:%d" % TupleSubclass(("test", 7)) == "test:7"

class StringSubclass(str):
    def __str__(self):
        return "string override"

    def __repr__(self):
        return "repr override"

    def __getitem__(self, key):
        raise AssertionError("format must use the underlying payload")

assert "%s %r" % (StringSubclass("x"), StringSubclass("x")) == "string override repr override"
assert StringSubclass("%d") % 9 == "9"
assert (StringSubclass("%d") % 9).__class__ is str

class Reflected(str):
    def __rmod__(self, other):
        return "reflected " + other

def same_site(fmt, value):
    return fmt % value

assert same_site("%s", "x") == "x"
assert same_site("%s", Reflected("x")) == "reflected %s"
assert same_site("%d", 3) == "3"
assert same_site(12, 5) == 2
assert same_site("%s", "y") == "y"

class IntSubclass(int):
    def __str__(self):
        return "int str"

    def __repr__(self):
        return "int repr"

    def __int__(self):
        raise AssertionError("decimal formatting must use the integer payload")

    def __float__(self):
        return 7.25

class FloatSubclass(float):
    def __str__(self):
        return "float str"

    def __repr__(self):
        return "float repr"

    def __int__(self):
        return 17

    def __float__(self):
        raise AssertionError("fixed-point formatting must use the float payload")

i = IntSubclass(3)
f = FloatSubclass(2.5)
assert "%s %r %d %.2f" % (i, i, i, i) == "int str int repr 3 7.25"
assert "%s %r %d %.2f" % (f, f, f, f) == "float str float repr 17 2.50"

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
expect_error(TypeError, "%(x)s", ())
expect_error(TypeError, "%(x)s %s", {"x": 1})
expect_error(TypeError, "%d", "1")
expect_error(TypeError, "%f", "1")
expect_error(TypeError, "%q", ())
expect_error(ValueError, "%q", 1)
expect_error(ValueError, "%", ())
expect_error(ValueError, "%(broken", {})
expect_error(ValueError, "%5%", (1,))
expect_error(ValueError, "%999999999999999999999999s", "x")
expect_error(ValueError, "%.999999999999999999999999f", 1)
expect_error(KeyError, "%(missing)q", {})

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
