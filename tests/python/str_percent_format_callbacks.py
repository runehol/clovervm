events = []

class Text:
    def __str__(self):
        events.append("str")
        return "converted %d" % 42

    def __repr__(self):
        events.append("repr")
        return "represented"

class Lookup:
    def __get__(self, instance, owner):
        events.append("bind")
        return instance.lookup

class Fields(dict):
    __getitem__ = Lookup()

    def lookup(self, key):
        events.append(key)
        return dict.__getitem__(self, key)

fields = Fields()
fields["first"] = Text()
fields["second"] = Text()
fields["last"] = "tail"
format_string = "prefix " + "%(first)s/%(second)r/%(last)s"
assert format_string % fields == "prefix converted 42/represented/tail"
assert events == ["bind", "first", "str", "bind", "second", "repr", "bind", "last"]

events.clear()
try:
    "%(first)s %(missing)q" % fields
except KeyError:
    assert events == ["bind", "first", "str", "bind", "missing"]
else:
    raise AssertionError("mapping lookup must precede conversion validation")

events.clear()
try:
    "%s %" % (Text(),)
except ValueError:
    assert events == ["str"]
else:
    raise AssertionError("formatting must happen before parsing the later field")

class Failing:
    def __str__(self):
        raise ValueError("conversion failed")

try:
    "%s" % Failing()
except ValueError as error:
    assert str(error) == "conversion failed"
else:
    raise AssertionError("expected conversion failure")
